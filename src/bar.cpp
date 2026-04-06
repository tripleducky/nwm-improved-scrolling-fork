#include "bar.hpp"
#include "nwm.hpp"
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <cstring>
#include <ctime>
#include <cstdio>
#include <cctype>
#include <cerrno>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>

void nwm::bar_update_volume(Base &base) {
    static pid_t vol_pid = 0;
    static int vol_fd = -1;
    char out[2048] = "";
    ssize_t r;
    char buf[256];

    if (vol_pid == 0) {
        int pipefd[2];
        if (pipe(pipefd) == -1) return;
        pid_t pid = fork();
        if (pid == -1) {
            close(pipefd[0]); close(pipefd[1]);
            return;
        }
        if (pid == 0) {
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            // Do NOT redirect stderr: error messages would be parsed as 0% volume.
            close(pipefd[1]);
            execl("/usr/bin/wpctl", "wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@", (char *)NULL);
            _exit(127);
        }
        close(pipefd[1]);
        vol_pid = pid;
        vol_fd = pipefd[0];
        int flags = fcntl(vol_fd, F_GETFL, 0);
        if (flags != -1)
            fcntl(vol_fd, F_SETFL, flags | O_NONBLOCK);
    }

    while ((r = read(vol_fd, buf, sizeof(buf) - 1)) > 0) {
        buf[r] = '\0';
        strncat(out, buf, sizeof(out) - strlen(out) - 1);
    }
    if (r == -1 && (errno == EAGAIN || errno == EWOULDBLOCK))
        return;
    if (r == 0) {
        close(vol_fd);
        vol_fd = -1;
        int st;
        pid_t res = waitpid(vol_pid, &st, WNOHANG);
        if (res == -1 || res > 0)
            vol_pid = 0;
    }
    if (out[0] == '\0') return;

    float vol = 0.0f;
    int muted = 0;
    if (strstr(out, "[MUTED]")) muted = 1;

    char *pct = strchr(out, '%');
    if (pct) {
        char *q = pct - 1;
        while (q > out && isspace((unsigned char)*q)) q--;
        char *start = q;
        while (start > out && (isdigit((unsigned char)*(start - 1)) || *(start - 1) == '.'))
            start--;
        size_t len = (size_t)(q - start + 1);
        if (len > 0 && len < 64) {
            char numbuf[64] = {0};
            memcpy(numbuf, start, len);
            float perc = 0.0f;
            if (sscanf(numbuf, "%f", &perc) == 1)
                vol = perc > 1.0f ? perc / 100.0f : perc;
        }
    } else {
        char *p = strstr(out, "Volume:");
        if (p) {
            p += 7;
            while (*p && isspace((unsigned char)*p)) p++;
            float tmp = 0.0f;
            if (sscanf(p, "%f", &tmp) == 1) {
                if (tmp > 2.0f) vol = tmp / 100.0f;
                else if (tmp > 1.0f) vol = tmp;
                else vol = tmp;
            }
        } else {
            float tmp = 0.0f;
            if (sscanf(out, "%f", &tmp) == 1) {
                if (tmp > 2.0f) vol = tmp / 100.0f;
                else if (tmp > 1.0f) vol = tmp;
                else vol = tmp;
            }
        }
    }

    int percent = (int)(vol * 100.0f + 0.5f);
    char vbuf[32];
    snprintf(vbuf, sizeof(vbuf), "VOL: %d%%%s", percent, muted ? " (M)" : "");
    base.bar.volume_text = vbuf;
}

void nwm::bar_init(Base &base) {
    base.bar.height = base.bar_height;
    base.bar.hover_segment = -1;
    base.bar.systray_width = 0;
    base.bar.status_text = "";
    // Volume text is populated on the first event-loop tick via bar_update_volume.
    // Doing a sync read here races with PipeWire's volume-restore and shows 0%.
    base.bar.volume_text = "VOL";

    Monitor *mon = get_current_monitor(base);
    if (mon) {
        base.bar.width = mon->width;
        base.bar.x = mon->x;
        if (base.bar_position == 1) {
            base.bar.y = mon->y + mon->height - base.bar_height;
        } else {
            base.bar.y = mon->y;
        }
    } else {
        base.bar.width = WIDTH(base.display, base.screen);
        base.bar.x = 0;
        if (base.bar_position == 1) {
            base.bar.y = HEIGHT(base.display, base.screen) - base.bar_height;
        } else {
            base.bar.y = 0;
        }
    }

    XSetWindowAttributes attrs;
    attrs.background_pixel = base.bar_bg_color;
    attrs.override_redirect = True;
    attrs.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask |
                       PointerMotionMask | Button4MotionMask | Button5MotionMask;

    base.bar.window = XCreateWindow(
        base.display, base.root,
        base.bar.x, base.bar.y,
        base.bar.width, base.bar.height,
        0,
        DefaultDepth(base.display, base.screen),
        CopyFromParent,
        DefaultVisual(base.display, base.screen),
        CWBackPixel | CWOverrideRedirect | CWEventMask,
        &attrs
    );

    XMapWindow(base.display, base.bar.window);
    XRaiseWindow(base.display, base.bar.window);

    base.bar.xft_draw = XftDrawCreate(
        base.display, base.bar.window,
        DefaultVisual(base.display, base.screen),
        DefaultColormap(base.display, base.screen)
    );

    auto create_color = [&](unsigned long hex, XftColor& color) {
        XRenderColor xrender_color = {
            static_cast<unsigned short>(((hex >> 16) & 0xFF) * 257),
            static_cast<unsigned short>(((hex >> 8) & 0xFF) * 257),
            static_cast<unsigned short>((hex & 0xFF) * 257),
            65535
        };
        XftColorAllocValue(base.display, DefaultVisual(base.display, base.screen),
                           DefaultColormap(base.display, base.screen),
                           &xrender_color, &color);
    };

    create_color(base.bar_fg_color, base.bar.xft_fg);
    create_color(base.bar_bg_color, base.bar.xft_bg);
    create_color(base.bar_active_color, base.bar.xft_active);
    create_color(base.bar_inactive_color, base.bar.xft_inactive);
    create_color(base.bar_accent_color, base.bar.xft_accent);

    bar_update_status_text(base);
}

void nwm::bar_update_geometry(Base &base) {
    Monitor *mon = get_current_monitor(base);
    if (!mon) return;

    base.bar.width = mon->width;
    base.bar.x = mon->x;
    if (base.bar_position == 1) {
        base.bar.y = mon->y + mon->height - base.bar_height;
    } else {
        base.bar.y = mon->y;
    }

    XMoveResizeWindow(base.display, base.bar.window,
                      base.bar.x, base.bar.y,
                      base.bar.width, base.bar.height);
    XRaiseWindow(base.display, base.bar.window);
}

void nwm::bar_cleanup(Base &base) {
    if (base.bar.xft_draw) {
        XftDrawDestroy(base.bar.xft_draw);
        base.bar.xft_draw = nullptr;
    }

    auto free_color = [&](XftColor& color) {
        XftColorFree(base.display, DefaultVisual(base.display, base.screen),
                     DefaultColormap(base.display, base.screen), &color);
    };

    free_color(base.bar.xft_fg);
    free_color(base.bar.xft_bg);
    free_color(base.bar.xft_active);
    free_color(base.bar.xft_inactive);
    free_color(base.bar.xft_accent);

    if (base.bar.window) {
        XDestroyWindow(base.display, base.bar.window);
        base.bar.window = 0;
    }
}

void nwm::bar_update_status_text(Base &base) {
    Atom actual_type;
    int actual_format;
    unsigned long nitems, bytes_after;
    unsigned char *prop = nullptr;

    Atom wm_name = XInternAtom(base.display, "WM_NAME", False);

    if (XGetWindowProperty(base.display, base.root, wm_name, 0, 1024,
                          False, AnyPropertyType, &actual_type, &actual_format,
                          &nitems, &bytes_after, &prop) == Success && prop) {
        base.bar.status_text = std::string((char*)prop);
        XFree(prop);
    } else {
        base.bar.status_text = "";
    }
}

void nwm::bar_draw(Base &base) {
    Pixmap pixmap = XCreatePixmap(base.display, base.bar.window,
                                   base.bar.width, base.bar.height,
                                   DefaultDepth(base.display, base.screen));

    GC gc = XCreateGC(base.display, pixmap, 0, nullptr);

    XSetForeground(base.display, gc, base.bar_bg_color);
    XFillRectangle(base.display, pixmap, gc, 0, 0, base.bar.width, base.bar.height);

    XftDraw* pixmap_draw = XftDrawCreate(base.display, pixmap,
                                         DefaultVisual(base.display, base.screen),
                                         DefaultColormap(base.display, base.screen));

    base.bar.segments.clear();

    if (!base.xft_font || !pixmap_draw) {
        XFreeGC(base.display, gc);
        XFreePixmap(base.display, pixmap);
        return;
    }

    int x_offset = 0;
    int y_offset = base.bar.height / 2 + 6;

    // Draw date/time in top left
    {
        time_t now = time(nullptr);
        struct tm *tm_info = localtime(&now);
        char time_buf[64];
        strftime(time_buf, sizeof(time_buf), "%a %b %d %I:%M %p", tm_info);
        std::string time_str(time_buf);

        XGlyphInfo time_ext;
        XftTextExtentsUtf8(base.display, base.xft_font,
                          (XftChar8*)time_str.c_str(), time_str.length(),
                          &time_ext);

        XftDrawStringUtf8(pixmap_draw, &base.bar.xft_fg, base.xft_font,
                         x_offset + 8, y_offset,
                         (XftChar8*)time_str.c_str(), time_str.length());
        x_offset += time_ext.width + 16;
    }

    for (size_t i = 0; i < base.workspaces.size(); ++i) {
        std::string ws_label = base.widget[i % base.widget.size()];

        XGlyphInfo extents;
        XftTextExtentsUtf8(base.display, base.xft_font,
                          (XftChar8*)ws_label.c_str(), ws_label.length(),
                          &extents);

        int btn_width = extents.width + 16;
        int btn_height = base.bar.height;
        int btn_x = x_offset;
        int btn_y = 0;

        bool is_active = (i == base.current_workspace);
        bool has_windows = !base.workspaces[i].windows.empty();

        if (is_active) {
            XSetForeground(base.display, gc, base.bar.xft_active.pixel);
            XFillRectangle(base.display, pixmap, gc,
                          btn_x, btn_y, btn_width, btn_height);

            int square_size = 5;
            int square_margin = 2;
            XSetForeground(base.display, gc, base.bar_fg_color);
            XFillRectangle(base.display, pixmap, gc,
                          btn_x + square_margin,
                          btn_y + square_margin,
                          square_size, square_size);

            XftDrawStringUtf8(pixmap_draw, &base.bar.xft_fg, base.xft_font,
                             btn_x + 8, y_offset,
                             (XftChar8*)ws_label.c_str(), ws_label.length());
        } else if (has_windows) {
            XftDrawStringUtf8(pixmap_draw, &base.bar.xft_fg, base.xft_font,
                             btn_x + 8, y_offset,
                             (XftChar8*)ws_label.c_str(), ws_label.length());
        } else {
            XftDrawStringUtf8(pixmap_draw, &base.bar.xft_inactive, base.xft_font,
                             btn_x + 8, y_offset,
                             (XftChar8*)ws_label.c_str(), ws_label.length());
        }

        BarSegment seg;
        seg.x = btn_x;
        seg.y = btn_y;
        seg.width = btn_width;
        seg.height = btn_height;
        seg.workspace_index = i;
        seg.type = BarSegment::WORKSPACE;
        base.bar.segments.push_back(seg);

        x_offset += btn_width;
    }

    Monitor *mon = get_current_monitor(base);
    std::string layout_mode;

    if (mon) {
        auto &current_ws = get_current_workspace(base);

        int floating_count = 0;
        int total_count = 0;

        for (auto &w : current_ws.windows) {
            if (!w.is_fullscreen && w.monitor == mon->id) {
                total_count++;
                if (w.is_floating) {
                    floating_count++;
                }
            }
        }

        if (total_count > 0 && floating_count == total_count) {
            layout_mode = "><>";
        } else if (mon->horizontal_mode) {
            layout_mode = "[S]";
        } else {
            layout_mode = "[]=";
        }
    } else {
        layout_mode = "[]=";
    }

    XGlyphInfo layout_ext;
    XftTextExtentsUtf8(base.display, base.xft_font,
                      (XftChar8*)layout_mode.c_str(), layout_mode.length(),
                      &layout_ext);

    int layout_width = layout_ext.width + 16;

    XftDrawStringUtf8(pixmap_draw, &base.bar.xft_fg, base.xft_font,
                     x_offset + 8, y_offset,
                     (XftChar8*)layout_mode.c_str(), layout_mode.length());

    x_offset += layout_width;

    int status_width = 0;
    if (!base.bar.status_text.empty()) {
        XGlyphInfo status_extents;
        XftTextExtentsUtf8(base.display, base.xft_font,
                          (XftChar8*)base.bar.status_text.c_str(),
                          base.bar.status_text.length(),
                          &status_extents);
        status_width = status_extents.width + 20;
    }

    int volume_width = 0;
    if (!base.bar.volume_text.empty()) {
        XGlyphInfo vol_extents;
        XftTextExtentsUtf8(base.display, base.xft_font,
                          (XftChar8*)base.bar.volume_text.c_str(),
                          base.bar.volume_text.length(),
                          &vol_extents);
        volume_width = vol_extents.width + 20;
    }

    int title_bar_width = base.bar.width - x_offset - status_width - volume_width - base.bar.systray_width;

    XSetForeground(base.display, gc, base.bar.xft_active.pixel);
    XFillRectangle(base.display, pixmap, gc,
                  x_offset, 0, title_bar_width, base.bar.height);

    std::string window_title = "";
    if (base.focused_window) {
        window_title = get_window_title(base.display, base.focused_window->window);
        if (window_title.length() > 60) {
            window_title = window_title.substr(0, 57) + "...";
        }
    }

    if (!window_title.empty()) {
        XftDrawStringUtf8(pixmap_draw, &base.bar.xft_fg, base.xft_font,
                         x_offset + 8, y_offset,
                         (XftChar8*)window_title.c_str(), window_title.length());
    }

    if (!base.bar.volume_text.empty()) {
        int vol_x = base.bar.width - status_width - volume_width - base.bar.systray_width;
        XftDrawStringUtf8(pixmap_draw, &base.bar.xft_fg, base.xft_font,
                         vol_x + 10, y_offset,
                         (XftChar8*)base.bar.volume_text.c_str(),
                         base.bar.volume_text.length());
        BarSegment vseg;
        vseg.x = vol_x;
        vseg.y = 0;
        vseg.width = volume_width;
        vseg.height = base.bar.height;
        vseg.workspace_index = -1;
        vseg.type = BarSegment::VOLUME;
        base.bar.segments.push_back(vseg);
    }

    if (!base.bar.status_text.empty()) {
        int status_x = base.bar.width - status_width - base.bar.systray_width + 10;

        XftDrawStringUtf8(pixmap_draw, &base.bar.xft_fg, base.xft_font,
                         status_x, y_offset,
                         (XftChar8*)base.bar.status_text.c_str(),
                         base.bar.status_text.length());
    }

    XCopyArea(base.display, pixmap, base.bar.window, gc,
              0, 0, base.bar.width, base.bar.height, 0, 0);

    XftDrawDestroy(pixmap_draw);
    XFreeGC(base.display, gc);
    XFreePixmap(base.display, pixmap);
    XFlush(base.display);
}

void nwm::bar_update_workspaces(Base &base) {
    bar_draw(base);
}

void nwm::bar_update_time(Base &base) {
    bar_update_status_text(base);
}

void nwm::bar_handle_click(Base &base, int x, int y, int button) {
    if (button != Button1) return;

    for (const auto& seg : base.bar.segments) {
        if (x >= seg.x && x < seg.x + seg.width &&
            y >= seg.y && y < seg.y + seg.height) {
            if (seg.type == BarSegment::WORKSPACE && seg.workspace_index >= 0) {
                if (seg.workspace_index != (int)base.current_workspace) {
                    switch_workspace((void*)&seg.workspace_index, base);
                }
                break;
            } else if (seg.type == BarSegment::VOLUME) {
                pid_t pid = fork();
                if (pid == 0) {
                    execl("/usr/bin/wpctl", "wpctl", "set-mute",
                          "@DEFAULT_AUDIO_SINK@", "toggle", (char *)NULL);
                    _exit(127);
                }
                bar_update_volume(base);
                bar_draw(base);
                break;
            }
        }
    }
}

void nwm::bar_handle_motion(Base &base, int x, int y) {
    (void)base;
    (void)x;
    (void)y;
}

void nwm::bar_adjust_volume(Base &base, int delta_pct) {
    const char *delta = (delta_pct > 0) ? "5%+" : "5%-";
    pid_t pid = fork();
    if (pid == 0) {
        execl("/usr/bin/wpctl", "wpctl", "set-volume", "-l", "1.5",
              "@DEFAULT_AUDIO_SINK@", delta, (char *)NULL);
        _exit(127);
    }
    // Optimistic display: update volume_text immediately so the bar reflects
    // the change now, rather than waiting for the async wpctl get-volume.
    const std::string &vt = base.bar.volume_text;
    bool muted = strstr(vt.c_str(), "(M)") != nullptr;
    int cur_pct = -1;
    const char *colon = strchr(vt.c_str(), ':');
    if (colon) sscanf(colon + 2, "%d", &cur_pct);
    if (cur_pct >= 0) {
        int new_pct = cur_pct + delta_pct;
        if (new_pct < 0) new_pct = 0;
        if (new_pct > 150) new_pct = 150;
        char buf[32];
        snprintf(buf, sizeof(buf), "VOL: %d%%%s", new_pct, muted ? " (M)" : "");
        base.bar.volume_text = buf;
    }
    bar_draw(base);
    bar_update_volume(base); // async refresh to correct for rounding/external changes
}

void nwm::bar_toggle_mute(Base &base) {
    pid_t pid = fork();
    if (pid == 0) {
        execl("/usr/bin/wpctl", "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@",
              "toggle", (char *)NULL);
        _exit(127);
    }
    // Optimistic display: flip the mute indicator immediately
    const std::string &vt = base.bar.volume_text;
    bool muted = strstr(vt.c_str(), "(M)") != nullptr;
    int cur_pct = -1;
    const char *colon = strchr(vt.c_str(), ':');
    if (colon) sscanf(colon + 2, "%d", &cur_pct);
    if (cur_pct >= 0) {
        char buf[32];
        snprintf(buf, sizeof(buf), "VOL: %d%%%s", cur_pct, muted ? "" : " (M)");
        base.bar.volume_text = buf;
    }
    bar_draw(base);
    bar_update_volume(base);
}

void nwm::bar_handle_scroll(Base &base, int x, int direction, Time event_time) {
    // Check if scroll is over the volume widget
    for (const auto& seg : base.bar.segments) {
        if (seg.type == BarSegment::VOLUME &&
            x >= seg.x && x < seg.x + seg.width) {
            // Debounce: block double-fire events within 30ms
            static Time last_vol_scroll_time = 0;
            if (event_time != 0 && last_vol_scroll_time != 0 &&
                event_time - last_vol_scroll_time < 30)
                return;
            last_vol_scroll_time = event_time;
            bar_adjust_volume(base, direction > 0 ? -5 : 5);
            return;
        }
    }

    // Scroll elsewhere: switch workspace
    int next_ws = base.current_workspace;
    if (direction > 0) {
        next_ws = (base.current_workspace + 1) % NUM_WORKSPACES;
    } else {
        next_ws = (base.current_workspace - 1 + NUM_WORKSPACES) % NUM_WORKSPACES;
    }
    if (next_ws != (int)base.current_workspace) {
        switch_workspace((void*)&next_ws, base);
    }
}
