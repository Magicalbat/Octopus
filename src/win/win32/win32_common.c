
#include "win32_trackpad.c"

static b32 _w32_win_initialized = false;
static win_key _w32_keymap[256];

static LRESULT CALLBACK _w32_window_proc(
    HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam
);

static void _w32_update_win_dpi(window* win);
static b32 _w32_register_win_class(void);

window* win_create(mem_arena* arena, u32 width, u32 height, string8 title) {
    if (!_w32_win_initialized) {
        if (!SetProcessDpiAwarenessContext(
            DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        )) {
            warn_emit("Failed to set DPI awareness context");
        }

        if (!EnableMouseInPointer(true)) {
            warn_emit("Failed to enable mouse in pointer");
        }

        _w32_win_initialized = _w32_register_win_class();
    }

    if (!_w32_win_initialized) {
        return NULL;
    }

    mem_arena_temp maybe_temp = arena_temp_begin(arena);
    window* win = PUSH_STRUCT(maybe_temp.arena, window);

    win->width = width;
    win->height = height;
    win->plat_info = PUSH_STRUCT(maybe_temp.arena, _win_plat_info);

    win->plat_info->win_data_no_arena = (_w32_win_data){
        .win = win
    };

    RECT win_rect = { 0, 0, (i32)width, (i32)height };
    if (!AdjustWindowRect(&win_rect, WS_OVERLAPPEDWINDOW, FALSE)) {
        error_emit("Failed to adjust window rect");
        goto fail;
    }

    mem_arena_temp scratch = arena_scratch_get(NULL, 0);

    string16 title16 = str16_from_str8(scratch.arena, title, true);
    win->plat_info->window = CreateWindowW(
        W32_WIN_CLASS_NAME,
        title16.str,
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        win_rect.right - win_rect.left, win_rect.bottom - win_rect.top,
        NULL, NULL, NULL, NULL
    );
    arena_scratch_release(scratch);

    if (win->plat_info->window == NULL) {
        error_emit("Failed to create window");
        goto fail;
    }

    win->plat_info->trackpad_context = _w32_trackpad_init(
        arena, win->plat_info->window
    );

    SetWindowLongPtrW(
        win->plat_info->window,
        GWLP_USERDATA,
        (LONG_PTR)(&win->plat_info->win_data_no_arena)
    );

    if (!_win_equip_gfx(arena, win)) {
        goto fail;
    }

    ShowWindow(win->plat_info->window, SW_SHOW);

    _w32_update_win_dpi(win);

    return win;

fail:
    if (win->plat_info->window != NULL) {
        DestroyWindow(win->plat_info->window);
    }

    arena_temp_end(maybe_temp);
    return NULL;
}

void win_destroy(window* win) {
    if (win == NULL) { return; }

    _win_unequip_gfx(win);
    DestroyWindow(win->plat_info->window);
}

void win_process_events(mem_arena* frame_arena, window* win) {
    win->first_event = NULL;
    win->last_event = NULL;

    win->prev_mouse_pos = win->cur_mouse_pos;
    memcpy(
        win->prev_mouse_buttons,
        win->cur_mouse_buttons,
        sizeof(win->prev_mouse_buttons[0]) * WIN_MB_COUNT
    );
    memcpy(
        win->prev_keys,
        win->cur_keys,
        sizeof(win->prev_keys[0]) * WIN_KEY_COUNT
    );

    win->cur_scroll = (v2_f32){ 0 };
    win->cur_trackpad_zoom = 1.0f;

    _w32_trackpad_update(win->plat_info->trackpad_context);

    _w32_win_data data = { frame_arena, win };

    SetWindowLongPtrW(win->plat_info->window, GWLP_USERDATA, (LONG_PTR)(&data));

    // Processing events
    MSG msg = { 0 };
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    SetWindowLongPtrW(
        win->plat_info->window, 
        GWLP_USERDATA, 
        (LONG_PTR)(&win->plat_info->win_data_no_arena)
    );
}

#define _W32_MOUSE_POS(lParam) (v2_f32){ \
    (f32)((lParam) & 0xffff), \
    (f32)(((lParam) >> 16) & 0xffff) \
}

static void _w32_process_mousedown(
    LPARAM lParam, window* win,
    win_event* event, win_mouse_button mb
) {
    assert(mb < WIN_MB_COUNT);

    v2_f32 mouse_pos = _W32_MOUSE_POS(lParam);

    win->cur_mouse_pos = mouse_pos;
    win->cur_mouse_buttons[mb] = true;

    *event = (win_event) {
        .kind = WIN_EVENT_MOUSE_DOWN,
        .mouse_down = (win_event_mouse_down) {
            .pos = mouse_pos,
            .button = mb,
        }
    };
}

static void _w32_process_mouseup(
    LPARAM lParam, window* win,
    win_event* event, win_mouse_button mb
) {
    assert(mb < WIN_MB_COUNT);

    v2_f32 mouse_pos = _W32_MOUSE_POS(lParam);

    win->cur_mouse_pos = mouse_pos;
    win->cur_mouse_buttons[mb] = false;

    *event = (win_event) {
        .kind = WIN_EVENT_MOUSE_UP,
        .mouse_up = (win_event_mouse_up) {
            .pos = mouse_pos,
            .button = mb,
        }
    };
}

static void _w32_process_touches(
    // Must be a valid arena
    mem_arena* frame_arena,
    window* win,
    // The last event that gets implicity pushed to the event list by the 
    // default window_proc execution path
    win_event* last_event,
    POINTER_TOUCH_INFO* touch_infos,
    u32 entry_count
) {
    for (u32 i = 0; i < entry_count; i++) {
        POINTER_INFO* pointer_info = &touch_infos[i].pointerInfo;

        mem_arena_temp maybe_temp = arena_temp_begin(frame_arena);
        win_event* cur_event = i == entry_count - 1 ?
            last_event : PUSH_STRUCT(frame_arena, win_event);

        u64 perf_count = pointer_info->PerformanceCount;

        POINT wnd_pos = pointer_info->ptPixelLocation;
        ScreenToClient(win->plat_info->window, &wnd_pos);

        u32 pressure_unscaled = touch_infos[i].pressure;
        
        win_touch_info touch = {
            .id = pointer_info->pointerId,
            .time_us = perf_count * 1000000 / w32_perf_freq,
            .pos = (v2_f32){
                .x = (f32)wnd_pos.x,
                .y = (f32)wnd_pos.y,
            },
            .pressure = (f32)pressure_unscaled / 1024.0f,
        };

        if (pointer_info->pointerFlags & POINTER_FLAG_DOWN) {
            *cur_event = (win_event) {
                .kind = WIN_EVENT_TOUCH_DOWN,
                .touch_down = (win_event_touch_down) {
                    .touch_info = touch
                }
            };
        } else if (pointer_info->pointerFlags & POINTER_FLAG_UP) {
            *cur_event = (win_event) {
                .kind = WIN_EVENT_TOUCH_UP,
                .touch_up = (win_event_touch_up) {
                    .touch_info = touch
                }
            };
        } else if (pointer_info->pointerFlags & POINTER_FLAG_INCONTACT) {
            *cur_event = (win_event) {
                .kind = WIN_EVENT_TOUCH_UPDATE,
                .touch_update = (win_event_touch_update) {
                    .touch_info = touch
                }
            };
        } else {
            arena_temp_end(maybe_temp);
            continue;
        }

        SLL_PUSH_BACK(win->first_event, win->last_event, cur_event);
    }
}

static win_pen_flags _w32_translate_pen_flags(PEN_FLAGS flags) {
    win_pen_flags out = 0;

    if (flags & PEN_FLAG_ERASER) { out |= WIN_PEN_FLAG_ERASER; }
    if (flags & PEN_FLAG_BARREL) { out |= WIN_PEN_FLAG_BARREL; }

    return out;
}

static void _w32_process_pen_pointers(
    // Must be a valid arena
    mem_arena* frame_arena,
    window* win,
    // The last event that gets implicity pushed to the event list by the 
    // default window_proc execution path
    win_event* last_event,
    POINTER_PEN_INFO* pen_infos,
    u32 entry_count
) {
    for (u32 i = 0; i < entry_count; i++) {
        POINTER_INFO* pointer_info = &pen_infos[i].pointerInfo;

        mem_arena_temp maybe_temp = arena_temp_begin(frame_arena);
        win_event* cur_event = i == entry_count - 1 ?
            last_event : PUSH_STRUCT(frame_arena, win_event);

        u64 perf_count = pointer_info->PerformanceCount;

        POINT wnd_pos = pointer_info->ptPixelLocation;
        ScreenToClient(win->plat_info->window, &wnd_pos);

        win_pen_info pen_sample = {
            .id = pointer_info->pointerId,
            .flags = _w32_translate_pen_flags(pen_infos[i].penFlags),
            .time_us = perf_count * 1000000 / w32_perf_freq,
            .pos = (v2_f32){
                .x = (f32)wnd_pos.x,
                .y = (f32)wnd_pos.y,
            },
        };

        if (pen_infos[i].penMask & PEN_MASK_PRESSURE) {
            pen_sample.pressure = (f32)pen_infos[i].pressure / 1024;
        }

        if (pen_infos[i].penMask & PEN_MASK_ROTATION) {
            pen_sample.rotation = (f32)pen_infos[i].rotation / 180.0f * (f32)PI;
        }

        if (pen_infos[i].penMask & PEN_MASK_TILT_X) {
            pen_sample.tilt.x = (f32)pen_infos[i].tiltX / 180.0f * (f32)PI;
        }

        if (pen_infos[i].penMask & PEN_MASK_TILT_Y) {
            pen_sample.tilt.y = (f32)pen_infos[i].tiltY / 180.0f * (f32)PI;
        }

        if (pointer_info->pointerFlags & POINTER_FLAG_DOWN) {
            *cur_event = (win_event) {
                .kind = WIN_EVENT_PEN_DOWN,
                .pen_down = (win_event_pen_down) {
                    .pen_info = pen_sample,
                }
            };
        } else if (pointer_info->pointerFlags & POINTER_FLAG_UP) {
            *cur_event = (win_event) {
                .kind = WIN_EVENT_PEN_UP,
                .pen_up = (win_event_pen_up) {
                    .pen_info = pen_sample,
                }
            };
        } else if (pointer_info->pointerFlags & POINTER_FLAG_INCONTACT) {
            *cur_event = (win_event) {
                .kind = WIN_EVENT_PEN_UPDATE,
                .pen_update = (win_event_pen_update) {
                    .pen_info = pen_sample,
                }
            };
        } else {
            arena_temp_end(maybe_temp);
            continue;
        }

        SLL_PUSH_BACK(win->first_event, win->last_event, cur_event);
    }
}

static LRESULT CALLBACK _w32_window_proc(
    HWND hWnd, UINT uMsg,
    WPARAM wParam, LPARAM lParam
) {
    _w32_win_data* data = (_w32_win_data*)GetWindowLongPtr(hWnd, GWLP_USERDATA);

    if (data == NULL) { 
        return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    }

    mem_arena* frame_arena = data->frame_arena;
    window* win = data->win;

    mem_arena_temp maybe_temp = { 0 };
    b32 post_event = false;
    b32 return_def = false;

    // This is so that the rest can execute fine without
    win_event dummy_event = { 0 };
    win_event* event = &dummy_event;

    if (frame_arena != NULL) {
        maybe_temp = arena_temp_begin(frame_arena);
        post_event = true;
        event = PUSH_STRUCT(frame_arena, win_event);
    }

    switch (uMsg) {
        case WM_INPUT: {
            // This updates win->trackpad_zoom and produces
            // WIN_EVENT_TRACKPAD_ZOOM events
            b32 emitted = _w32_trackpad_detect_zoom(
                win, win->plat_info->trackpad_context,
                event, lParam
            );

            post_event = emitted;
        } break;

        case WM_MOUSEMOVE: {
            v2_f32 mouse_pos = _W32_MOUSE_POS(lParam);

            win->cur_mouse_pos = mouse_pos;

            *event = (win_event) {
                .kind = WIN_EVENT_MOUSE_MOVE,
                .mouse_move = (win_event_mouse_move) {
                    .pos = mouse_pos
                }
            };
        } break;

        case WM_MOUSEWHEEL: {
            _w32_trackpad_context* tc = win->plat_info->trackpad_context;

            if (tc != NULL && tc->gesture_state == _W32_TRACKPAD_GES_ZOOM) {
                post_event = false;
            } else {
                i32 delta_unscaled = (i32)GET_WHEEL_DELTA_WPARAM(wParam);
                f32 delta_y = (f32)delta_unscaled / (f32)WHEEL_DELTA;

                win->cur_scroll.y += delta_y;

                *event = (win_event) {
                    .kind = WIN_EVENT_SCROLL,
                    .scroll = (win_event_scroll) {
                        .delta.y = delta_y
                    }
                };
            }
        } break;

        case WM_MOUSEHWHEEL: {
            i32 delta_unscaled = (i32)GET_WHEEL_DELTA_WPARAM(wParam);
            f32 delta_x = (f32)delta_unscaled / (f32)WHEEL_DELTA;

            win->cur_scroll.x += delta_x;

            *event = (win_event) {
                .kind = WIN_EVENT_SCROLL,
                .scroll = (win_event_scroll) {
                    .delta.x = delta_x
                }
            };
        } break;

        case WM_LBUTTONDOWN: {
            _w32_process_mousedown(lParam, win, event, WIN_MB_LEFT);
        } break;
        case WM_LBUTTONUP: {
            _w32_process_mouseup(lParam, win, event, WIN_MB_LEFT);
        } break;

        case WM_MBUTTONDOWN: {
            _w32_process_mousedown(lParam, win, event, WIN_MB_MIDDLE);
        } break;

        case WM_MBUTTONUP: {
            _w32_process_mouseup(lParam, win, event, WIN_MB_MIDDLE);
        } break;

        case WM_RBUTTONDOWN: {
            _w32_process_mousedown(lParam, win, event, WIN_MB_RIGHT);
        } break;

        case WM_RBUTTONUP: {
            _w32_process_mouseup(lParam, win, event, WIN_MB_RIGHT);
        } break;

        case WM_KEYDOWN: {
            win_key key = wParam <= ARRAY_LEN(_w32_keymap) ?
                _w32_keymap[wParam] : WIN_KEY_NONE;

            win->cur_keys[key] = true;

            *event = (win_event) {
                .kind = WIN_EVENT_KEY_DOWN,
                .key_down = (win_event_key_down) {
                    .key = key
                }
            };
        } break;

        case WM_KEYUP: {
            win_key key = wParam <= ARRAY_LEN(_w32_keymap) ?
                _w32_keymap[wParam] : WIN_KEY_NONE;

            win->cur_keys[key] = false;

            *event = (win_event) {
                .kind = WIN_EVENT_KEY_UP,
                .key_up = (win_event_key_up) {
                    .key = key
                }
            };
        } break;

        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP: {
            // Unlike mouse events, pointer updates do not update any window
            // state as a side effect, only produce events in the event list.
            // As such, it requires having a valid frame arena
            if (frame_arena == NULL) {
                post_event = false;
                return_def = true;
                break;
            }

            u32 pointer_id = GET_POINTERID_WPARAM(wParam);
            POINTER_INFO pointer_info = { 0 };

            if (!GetPointerInfo(pointer_id, &pointer_info)) {
                post_event = false;
                break;
            }

            u32 entry_count = pointer_info.historyCount;

            if (pointer_info.pointerType == PT_TOUCH) {
                mem_arena_temp scratch = arena_scratch_get(&frame_arena, 1);

                POINTER_TOUCH_INFO* touch_infos = PUSH_ARRAY(
                    scratch.arena,
                    POINTER_TOUCH_INFO,
                    entry_count
                );

                if (!GetPointerTouchInfoHistory(
                    pointer_id, &entry_count, touch_infos
                ) || entry_count != pointer_info.historyCount) {
                    post_event = false;
                    arena_scratch_release(scratch);
                    break;
                }

                _w32_process_touches(
                    frame_arena, win, event,
                    touch_infos, entry_count
                );

                arena_scratch_release(scratch);
            } else if (pointer_info.pointerType == PT_PEN) {
                mem_arena_temp scratch = arena_scratch_get(&frame_arena, 1);

                POINTER_PEN_INFO* pen_infos = PUSH_ARRAY(
                    scratch.arena,
                    POINTER_PEN_INFO,
                    entry_count
                );

                if (!GetPointerPenInfoHistory(
                    pointer_id, &entry_count, pen_infos
                ) || entry_count != pointer_info.historyCount) {
                    post_event = false;
                    arena_scratch_release(scratch);
                    break;
                }

                _w32_process_pen_pointers(
                    frame_arena, win, event,
                    pen_infos, entry_count
                );

                arena_scratch_release(scratch);
            } else {
                return_def = true;
            }
        } break;

        case WM_DPICHANGED: {
            post_event = false;

            const RECT* new_win_rect = (RECT*)lParam;
            SetWindowPos(
                win->plat_info->window, NULL,
                new_win_rect->left, new_win_rect->top,
                new_win_rect->right - new_win_rect->left,
                new_win_rect->bottom - new_win_rect->top,
                SWP_NOZORDER | SWP_NOACTIVATE
            );

            _w32_update_win_dpi(win);
        } break;

        case WM_SIZE: {
            post_event = false;

            u32 width = (u32)LOWORD(lParam);
            u32 height = (u32)HIWORD(lParam);

            win->width = width;
            win->height = height;
        } break;

        case WM_CLOSE: {
            post_event = false;

            win->flags |= WIN_FLAG_SHOULD_CLOSE;
        } break;

        default: {
            return DefWindowProcW(hWnd, uMsg, wParam, lParam);
        } break;
    }

    if (post_event) {
        SLL_PUSH_BACK(win->first_event, win->last_event, event);
    } else if (maybe_temp.arena != NULL) {
        arena_temp_end(maybe_temp);
    }

    return return_def ? DefWindowProcW(hWnd, uMsg, wParam, lParam) : 0;
}

static void _w32_update_win_dpi(window* win) {
    HMONITOR monitor = MonitorFromWindow(
        win->plat_info->window,
        MONITOR_DEFAULTTONEAREST
    );

    u32 raw_dpi_x = 96, raw_dpi_y = 96;
    GetDpiForMonitor(monitor, MDT_RAW_DPI, &raw_dpi_x, &raw_dpi_y);
    u32 eff_dpi_x, eff_dpi_y = 96;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &eff_dpi_x, &eff_dpi_y);

    win->dpi.x = (f32)raw_dpi_x;
    win->dpi.y = (f32)raw_dpi_y;

    win->ui_scale.x = (f32)eff_dpi_x / 96.0f;
    win->ui_scale.y = (f32)eff_dpi_y / 96.0f;
}

static b32 _w32_register_win_class(void) {
    HINSTANCE module_handle = GetModuleHandleW(NULL);

    if (module_handle == NULL) {
        error_emit("Failed to get module handle");
        return false; 
    }

    WNDCLASSW wnd_class = (WNDCLASSW){
        .lpfnWndProc = _w32_window_proc,
        .hInstance = module_handle,
        .hCursor = LoadCursorW(NULL, IDC_ARROW),
        .lpszClassName = W32_WIN_CLASS_NAME 
    };

    ATOM atom = RegisterClassW(&wnd_class);

    if (!atom) {
        error_emit("Failed to register window class");
        return false;
    }

    return true;
}

static win_key _w32_keymap[256] = {
    [VK_BACK] = WIN_KEY_BACKSPACE,
    [VK_TAB] = WIN_KEY_TAB,
    [VK_RETURN] = WIN_KEY_ENTER,
    [VK_CAPITAL] = WIN_KEY_CAPSLOCK,
    [VK_ESCAPE] = WIN_KEY_ESCAPE,
    [VK_SPACE] = WIN_KEY_SPACE,
    [VK_PRIOR] = WIN_KEY_PAGEUP,
    [VK_NEXT] = WIN_KEY_PAGEDOWN,
    [VK_END] = WIN_KEY_END,
    [VK_HOME] = WIN_KEY_HOME,
    [VK_LEFT] = WIN_KEY_ARROW_LEFT,
    [VK_UP] = WIN_KEY_ARROW_UP,
    [VK_RIGHT] = WIN_KEY_ARROW_RIGHT,
    [VK_DOWN] = WIN_KEY_ARROW_DOWN,
    [VK_INSERT] = WIN_KEY_INSERT,
    [VK_DELETE] = WIN_KEY_DELETE,
    ['0'] = WIN_KEY_0,
    ['1'] = WIN_KEY_1,
    ['2'] = WIN_KEY_2,
    ['3'] = WIN_KEY_3,
    ['4'] = WIN_KEY_4,
    ['5'] = WIN_KEY_5,
    ['6'] = WIN_KEY_6,
    ['7'] = WIN_KEY_7,
    ['8'] = WIN_KEY_8,
    ['9'] = WIN_KEY_9,
    ['A'] = WIN_KEY_A,
    ['B'] = WIN_KEY_B,
    ['C'] = WIN_KEY_C,
    ['D'] = WIN_KEY_D,
    ['E'] = WIN_KEY_E,
    ['F'] = WIN_KEY_F,
    ['G'] = WIN_KEY_G,
    ['H'] = WIN_KEY_H,
    ['I'] = WIN_KEY_I,
    ['J'] = WIN_KEY_J,
    ['K'] = WIN_KEY_K,
    ['L'] = WIN_KEY_L,
    ['M'] = WIN_KEY_M,
    ['N'] = WIN_KEY_N,
    ['O'] = WIN_KEY_O,
    ['P'] = WIN_KEY_P,
    ['Q'] = WIN_KEY_Q,
    ['R'] = WIN_KEY_R,
    ['S'] = WIN_KEY_S,
    ['T'] = WIN_KEY_T,
    ['U'] = WIN_KEY_U,
    ['V'] = WIN_KEY_V,
    ['W'] = WIN_KEY_W,
    ['X'] = WIN_KEY_X,
    ['Y'] = WIN_KEY_Y,
    ['Z'] = WIN_KEY_Z,
    [VK_NUMPAD0] = WIN_KEY_NUMPAD_0,
    [VK_NUMPAD1] = WIN_KEY_NUMPAD_1,
    [VK_NUMPAD2] = WIN_KEY_NUMPAD_2,
    [VK_NUMPAD3] = WIN_KEY_NUMPAD_3,
    [VK_NUMPAD4] = WIN_KEY_NUMPAD_4,
    [VK_NUMPAD5] = WIN_KEY_NUMPAD_5,
    [VK_NUMPAD6] = WIN_KEY_NUMPAD_6,
    [VK_NUMPAD7] = WIN_KEY_NUMPAD_7,
    [VK_NUMPAD8] = WIN_KEY_NUMPAD_8,
    [VK_NUMPAD9] = WIN_KEY_NUMPAD_9,
    [VK_MULTIPLY] = WIN_KEY_NUMPAD_MULTIPLY,
    [VK_ADD] = WIN_KEY_NUMPAD_ADD,
    [VK_SUBTRACT] = WIN_KEY_NUMPAD_SUBTRACT,
    [VK_DECIMAL] = WIN_KEY_NUMPAD_DECIMAL,
    [VK_DIVIDE] = WIN_KEY_NUMPAD_DIVIDE,
    [VK_F1] = WIN_KEY_F1,
    [VK_F2] = WIN_KEY_F2,
    [VK_F3] = WIN_KEY_F3,
    [VK_F4] = WIN_KEY_F4,
    [VK_F5] = WIN_KEY_F5,
    [VK_F6] = WIN_KEY_F6,
    [VK_F7] = WIN_KEY_F7,
    [VK_F8] = WIN_KEY_F8,
    [VK_F9] = WIN_KEY_F9,
    [VK_F10] = WIN_KEY_F10,
    [VK_F11] = WIN_KEY_F11,
    [VK_F12] = WIN_KEY_F12,
    [VK_NUMLOCK] = WIN_KEY_NUM_LOCK,
    [VK_SCROLL] = WIN_KEY_SCROLL_LOCK,
    [VK_SHIFT] = WIN_KEY_SHIFT,
    [VK_CONTROL] = WIN_KEY_CONTROL,
    [VK_MENU] = WIN_KEY_ALT,
    [VK_LSHIFT] = WIN_KEY_SHIFT,
    [VK_RSHIFT] = WIN_KEY_SHIFT,
    [VK_LCONTROL] = WIN_KEY_CONTROL,
    [VK_RCONTROL] = WIN_KEY_CONTROL,
    [VK_LMENU] = WIN_KEY_ALT,
    [VK_RMENU] = WIN_KEY_ALT,
    [VK_OEM_1] = WIN_KEY_SEMICOLON,
    [VK_OEM_PLUS] = WIN_KEY_EQUAL,
    [VK_OEM_COMMA] = WIN_KEY_COMMA,
    [VK_OEM_MINUS] = WIN_KEY_MINUS,
    [VK_OEM_PERIOD] = WIN_KEY_PERIOD,
    [VK_OEM_2] = WIN_KEY_FORWARDSLASH,
    [VK_OEM_3] = WIN_KEY_BACKTICK,
    [VK_OEM_4] = WIN_KEY_LBRACKET,
    [VK_OEM_5] = WIN_KEY_BACKSLASH,
    [VK_OEM_6] = WIN_KEY_RBRACKET,
    [VK_OEM_7] = WIN_KEY_APOSTROPHE,
};

