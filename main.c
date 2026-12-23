/*
 * The browser of FOS TV: runs WPE WebKit without a screen, hands its pictures to FOS and does what FOS says.
 * See sdk/fos_screen.h of FOS TV for the packets. It works as a user without rights, in a file system that
 * has nothing but the engine, and every page runs in one more sandbox, that of WebKit.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <glob.h>
#include <libsoup/soup.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wpe/headless/wpe-headless.h>
#include <wpe/webkit.h>
#include <wpe/wpe-platform.h>
#include "fos_screen.h"
#include "page.inc"

#define WORLD "fos"

enum { QUEUE = 2 };

static struct {
    GMainLoop *loop;
    WebKitWebView *web;
    WebKitNetworkSession *session;
    WebKitUserContentManager *content;
    WebKitUserContentFilterStore *store;
    WebKitUserContentFilter *ads;
    WPEView *view;
    WPEBuffer *numbers[SCREEN_SLOTS];
    void *memory[SCREEN_SLOTS]; /* For pictures made without the graphics processor. */
    size_t memory_size[SCREEN_SLOTS];
    WPEBuffer *shown, *queue[QUEUE];
    int queued;
    bool held; /* The engine waits until FOS shows a picture. */
    WebKitOptionMenu *menu;
    WebKitScriptDialog *dialog;
    char *blocked; /* The last window that was kept closed. */
    bool page_full, block_ads, small;
    double scale;
    double x, y;
    char moves[2]; /* Keys that wait until the page has done the last one. */
    int waiting;
    bool moving, busy;
    guint busy_timer;
    gint64 light_at;
} app;

/* Packets */

static void put(ScreenPacket *packet, const int *files, int count) {
    char control[CMSG_SPACE(sizeof(int) * 4)] = {0};
    struct iovec part = {packet, SCREEN_HEAD + (packet->kind == SCREEN_BUFFER ? sizeof(ScreenPlanes) : strlen(packet->text))};
    struct msghdr message = {.msg_iov = &part, .msg_iovlen = 1};
    if (count) {
        message.msg_control = control;
        message.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)count);
        struct cmsghdr *header = CMSG_FIRSTHDR(&message);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)count);
        memcpy(CMSG_DATA(header), files, sizeof(int) * (size_t)count);
    }
    while (sendmsg(SCREEN_SOCKET, &message, MSG_NOSIGNAL) < 0) if (errno != EINTR) exit(1);
}

static void tell(const char *word, const char *value) {
    static ScreenPacket packet;
    packet = (ScreenPacket){.kind = SCREEN_TELL};
    g_snprintf(packet.text, sizeof(packet.text), "%s%s%s", word, value && *value ? " " : "", value ? value : "");
    /* Never the half of a letter. */
    const char *end;
    if (!g_utf8_validate(packet.text, -1, &end)) packet.text[end - packet.text] = '\0';
    put(&packet, NULL, 0);
}

/* Pictures */

/*
 * The size is in the units of the page, and the pictures of a page have exactly that size: in the full size of the TV the
 * Pi scrolls with half the pictures and stands still now and then. Only a film in full screen gets the size times the scale.
 */
static void pictures_size(bool small) {
    if (app.small == small || app.scale <= 1) return;
    app.small = small;
    if (g_getenv("FOS_TEST_SCREEN")) fprintf(stderr, "FOS_BROWSER_SIZE %s\n", small ? "small" : "whole");
    wpe_toplevel_scale_changed(wpe_view_get_toplevel(app.view), small ? 1 : app.scale);
}

static void buffer_gone(gpointer data) {
    int number = GPOINTER_TO_INT(data) - 1;
    if (app.memory[number]) munmap(app.memory[number], app.memory_size[number]);
    app.memory[number] = NULL;
    app.numbers[number] = NULL;
    put(&(ScreenPacket){.kind = SCREEN_LOST, .a = number}, NULL, 0);
}

static int buffer_number(WPEBuffer *buffer) {
    int number = GPOINTER_TO_INT(wpe_buffer_get_user_data(buffer)) - 1;
    if (number >= 0) return number;
    for (number = 0; number < SCREEN_SLOTS && app.numbers[number]; ++number) {}
    if (number == SCREEN_SLOTS) return -1;
    ScreenPacket packet = {.kind = SCREEN_BUFFER, .a = number, .b = wpe_buffer_get_width(buffer), .c = wpe_buffer_get_height(buffer)};
    ScreenPlanes planes = {0};
    int files[4], count = 1;
    if (WPE_IS_BUFFER_DMA_BUF(buffer)) {
        WPEBufferDMABuf *shared = WPE_BUFFER_DMA_BUF(buffer);
        packet.d = (int32_t)wpe_buffer_dma_buf_get_format(shared);
        planes.modifier = wpe_buffer_dma_buf_get_modifier(shared);
        planes.planes = MIN(wpe_buffer_dma_buf_get_n_planes(shared), 4);
        count = (int)planes.planes;
        for (guint i = 0; i < planes.planes; ++i) {
            files[i] = wpe_buffer_dma_buf_get_fd(shared, i);
            planes.offsets[i] = wpe_buffer_dma_buf_get_offset(shared, i);
            planes.strides[i] = wpe_buffer_dma_buf_get_stride(shared, i);
        }
    } else if (WPE_IS_BUFFER_SHM(buffer)) {
        planes.strides[0] = wpe_buffer_shm_get_stride(WPE_BUFFER_SHM(buffer));
        size_t size = (size_t)planes.strides[0] * (size_t)packet.c;
        files[0] = memfd_create("fos-screen", MFD_CLOEXEC);
        if (files[0] < 0 || ftruncate(files[0], (off_t)size) != 0) return -1;
        app.memory[number] = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, files[0], 0);
        app.memory_size[number] = size;
        if (app.memory[number] == MAP_FAILED) exit(1);
    } else return -1;
    memcpy(packet.text, &planes, sizeof(planes));
    app.numbers[number] = buffer;
    wpe_buffer_set_user_data(buffer, GINT_TO_POINTER(number + 1), buffer_gone);
    put(&packet, files, count);
    if (!planes.planes) close(files[0]);
    return number;
}

static gboolean frame_taken(gpointer data) {
    (void)data;
    WPEBuffer *last = app.queued ? app.queue[app.queued - 1] : app.shown;
    if (last) wpe_view_buffer_rendered(app.view, last);
    return G_SOURCE_REMOVE;
}

/* In place of the one of the headless view, which throws the pictures away. */
static gboolean render(WPEView *view, WPEBuffer *buffer, const WPERectangle *damage, guint count, GError **error) {
    (void)view;
    (void)damage;
    (void)count;
    int number = buffer_number(buffer);
    if (number < 0) {
        g_set_error_literal(error, WPE_VIEW_ERROR, WPE_VIEW_ERROR_RENDER_FAILED, "unknown kind of buffer");
        return FALSE;
    }
    if (app.memory[number]) {
        gsize size;
        const void *data = g_bytes_get_data(wpe_buffer_shm_get_data(WPE_BUFFER_SHM(buffer)), &size);
        memcpy(app.memory[number], data, MIN(size, app.memory_size[number]));
    }
    app.queue[app.queued++] = g_object_ref(buffer);
    put(&(ScreenPacket){.kind = SCREEN_FRAME, .a = number}, NULL, 0);
    /* One picture may wait for the screen while the next one is made. */
    if (app.queued < QUEUE) g_idle_add_full(G_PRIORITY_HIGH, frame_taken, NULL, NULL);
    else app.held = true;
    return TRUE;
}

/* FOS shows this picture now, so it no longer needs the ones before it. */
static void frame_shown(int number) {
    int at = 0;
    while (at < app.queued && GPOINTER_TO_INT(wpe_buffer_get_user_data(app.queue[at])) - 1 != number) ++at;
    if (at == app.queued) return;
    WPEBuffer *before = app.shown;
    app.shown = app.queue[at];
    if (before) {
        if (before != app.shown) wpe_view_buffer_released(app.view, before);
        g_object_unref(before);
    }
    for (int i = 0; i < at; ++i) {
        if (app.queue[i] != app.shown) wpe_view_buffer_released(app.view, app.queue[i]);
        g_object_unref(app.queue[i]);
    }
    app.queued -= at + 1;
    memmove(app.queue, app.queue + at + 1, sizeof(app.queue[0]) * (size_t)app.queued);
    if (app.held) {
        app.held = false;
        frame_taken(NULL);
    }
}

/* The page */

static void script_done(GObject *object, GAsyncResult *result, gpointer data) {
    (void)data;
    GError *error = NULL;
    JSCValue *value = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(object), result, &error);
    if (value) g_object_unref(value);
    if (error) {
        if (g_getenv("FOS_TEST_SCREEN")) fprintf(stderr, "FOS_BROWSER_SCRIPT %s\n", error->message);
        g_error_free(error);
    }
}

G_GNUC_PRINTF(1, 2) static void script(const char *format, ...) {
    va_list list;
    va_start(list, format);
    char *text = g_strdup_vprintf(format, list);
    va_end(list);
    webkit_web_view_evaluate_javascript(app.web, text, -1, WORLD, NULL, NULL, script_done, NULL);
    g_free(text);
}

/*
 * A page that is busy answers late. Its keys must not pile up and all run at once afterwards, so at most two wait,
 * and FOS hears that the page is busy.
 */
static void move(char direction);

static gboolean move_late(gpointer data) {
    (void)data;
    app.busy_timer = 0;
    app.busy = true;
    tell("busy", "1");
    return G_SOURCE_REMOVE;
}

static void move_end(void) {
    app.moving = false;
    if (app.busy_timer) g_source_remove(app.busy_timer);
    app.busy_timer = 0;
    if (app.busy) tell("busy", "0");
    app.busy = false;
}

static void move_done(GObject *object, GAsyncResult *result, gpointer data) {
    script_done(object, result, data);
    move_end();
    if (!app.waiting) return;
    char next = app.moves[0];
    app.moves[0] = app.moves[1];
    --app.waiting;
    move(next);
}

static void move(char direction) {
    if (app.moving) {
        if (app.waiting == (int)G_N_ELEMENTS(app.moves)) --app.waiting;
        app.moves[app.waiting++] = direction;
        return;
    }
    app.moving = true;
    app.busy_timer = g_timeout_add(350, move_late, NULL);
    char *text = g_strdup_printf("fos.jump('%s', %d, %d)", direction == 'l' ? "left" : direction == 'r' ? "right" : direction == 'u' ? "up" : "down", (int)app.x, (int)app.y);
    webkit_web_view_evaluate_javascript(app.web, text, -1, WORLD, NULL, NULL, move_done, NULL);
    g_free(text);
}

static char *quoted(const char *text) {
    GString *out = g_string_new("\"");
    for (const char *at = text; *at; ++at) {
        if ((unsigned char)*at < 32 || *at == '"' || *at == '\\' || *at == '<') g_string_append_printf(out, "\\u%04x", (unsigned char)*at);
        else g_string_append_c(out, *at);
    }
    g_string_append_c(out, '"');
    return g_string_free(out, FALSE);
}

static void state_changed(void) {
    char value[80];
    const char *uri = webkit_web_view_get_uri(app.web);
    /* An empty page stands for the first page of the browser. What was before it does not come back. */
    WebKitBackForwardListItem *before = webkit_back_forward_list_get_back_item(webkit_web_view_get_back_forward_list(app.web));
    bool back = before && strcmp(webkit_back_forward_list_item_get_uri(before), "about:blank") != 0;
    g_snprintf(value, sizeof(value), "%d %d %d", back, webkit_web_view_can_go_forward(app.web), uri && g_str_has_prefix(uri, "https:"));
    tell("state", value);
}

static void on_title(void) { tell("title", webkit_web_view_get_title(app.web)); }

static void on_uri(void) {
    tell("url", webkit_web_view_get_uri(app.web));
    state_changed();
}

static void on_progress(void) {
    char value[16];
    g_snprintf(value, sizeof(value), "%d", webkit_web_view_is_loading(app.web) ? (int)(webkit_web_view_get_estimated_load_progress(app.web) * 100) : 100);
    tell("load", value);
}

static void window_open(void) {
    if (!app.blocked) return;
    webkit_web_view_load_uri(app.web, app.blocked);
    g_clear_pointer(&app.blocked, g_free);
}

static void on_load(WebKitWebView *web, WebKitLoadEvent event) {
    (void)web;
    if (event == WEBKIT_LOAD_COMMITTED) {
        pictures_size(true);
        tell("film", "none");
        tell("page", NULL);
        app.page_full = false;
        app.waiting = 0;
    }
    state_changed();
    on_progress();
}

static gboolean on_failed(WebKitWebView *web, WebKitLoadEvent event, const char *uri, GError *error) {
    (void)web;
    (void)event;
    (void)uri;
    if (g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED) || g_error_matches(error, WEBKIT_POLICY_ERROR, WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE) ||
        g_error_matches(error, WEBKIT_MEDIA_ERROR, WEBKIT_MEDIA_ERROR_WILL_HANDLE_LOAD)) return TRUE;
    tell("failed", error->message);
    return TRUE;
}

static gboolean on_untrusted(WebKitWebView *web, const char *uri, GTlsCertificate *certificate, GTlsCertificateFlags flags) {
    (void)web;
    (void)uri;
    (void)certificate;
    (void)flags;
    tell("untrusted", NULL);
    return TRUE;
}

static void on_crash(WebKitWebView *web, WebKitWebProcessTerminationReason reason) {
    (void)web;
    tell("crash", reason == WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT ? "memory" : "");
}

/* Whether both addresses belong to one owner, such as www.example.co.uk and cdn.example.co.uk. */
static bool same_site(const char *one, const char *two) {
    GUri *a = one ? g_uri_parse(one, SOUP_HTTP_URI_FLAGS, NULL) : NULL, *b = two ? g_uri_parse(two, SOUP_HTTP_URI_FLAGS, NULL) : NULL;
    bool same = false;
    if (a && b && g_uri_get_host(a) && g_uri_get_host(b)) {
        const char *first = soup_tld_get_base_domain(g_uri_get_host(a), NULL), *second = soup_tld_get_base_domain(g_uri_get_host(b), NULL);
        same = g_ascii_strcasecmp(first ? first : g_uri_get_host(a), second ? second : g_uri_get_host(b)) == 0;
    }
    if (a) g_uri_unref(a);
    if (b) g_uri_unref(b);
    return same;
}

static bool address_allowed(const char *uri) {
    return uri && (g_str_has_prefix(uri, "https://") || g_str_has_prefix(uri, "http://") || g_str_has_prefix(uri, "about:") || g_str_has_prefix(uri, "blob:"));
}

/*
 * YouTube has two sets of pages. The large ones keep this device busy for half a minute, the light ones show the film
 * after a few seconds and have larger pictures. YouTube lets the address choose, so nothing has to be pretended.
 */
static char *light_address(const char *uri) {
    GUri *parsed = uri ? g_uri_parse(uri, SOUP_HTTP_URI_FLAGS, NULL) : NULL;
    char *light = NULL;
    const char *host = parsed ? g_uri_get_host(parsed) : NULL, *path = parsed ? g_uri_get_path(parsed) : "", *query = parsed ? g_uri_get_query(parsed) : NULL;
    if (host && (!g_ascii_strcasecmp(host, "www.youtube.com") || !g_ascii_strcasecmp(host, "youtube.com"))) {
        static const char *const pages[] = {"/watch", "/results", "/shorts", "/playlist", "/channel/", "/feed/", "/live/", "/c/", "/user/", "/@"};
        bool page = !*path || !strcmp(path, "/");
        for (size_t i = 0; i < G_N_ELEMENTS(pages); ++i) page |= g_str_has_prefix(path, pages[i]);
        if (page) light = g_strdup_printf("https://m.youtube.com%s?%s%spersist_app=1&app=m", *path ? path : "/", query ? query : "", query && *query ? "&" : "");
    }
    if (parsed) g_uri_unref(parsed);
    return light;
}

/* There is one window. A link of the same site opens in it, anything else has to be asked for. */
static void window_wanted(WebKitNavigationAction *action) {
    const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
    if (!address_allowed(uri) || g_str_has_prefix(uri, "about:")) {
        tell("blocked", "");
        return;
    }
    if (webkit_navigation_action_is_user_gesture(action) && same_site(uri, webkit_web_view_get_uri(app.web))) {
        webkit_web_view_load_uri(app.web, uri);
        return;
    }
    g_free(app.blocked);
    app.blocked = g_strdup(uri);
    GUri *parsed = g_uri_parse(uri, SOUP_HTTP_URI_FLAGS, NULL);
    tell("blocked", parsed ? g_uri_get_host(parsed) : "");
    if (parsed) g_uri_unref(parsed);
}

/* A window that a script opens. */
static WebKitWebView *on_window(WebKitWebView *web, WebKitNavigationAction *action) {
    (void)web;
    window_wanted(action);
    return NULL;
}

static gboolean on_policy(WebKitWebView *web, WebKitPolicyDecision *decision, WebKitPolicyDecisionType type) {
    (void)web;
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        WebKitResponsePolicyDecision *response = WEBKIT_RESPONSE_POLICY_DECISION(decision);
        if (webkit_response_policy_decision_is_mime_type_supported(response)) return FALSE;
        if (webkit_response_policy_decision_is_main_frame_main_resource(response)) tell("download", NULL);
        webkit_policy_decision_ignore(decision);
        return TRUE;
    }
    WebKitNavigationAction *action = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
    if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        window_wanted(action);
        webkit_policy_decision_ignore(decision);
        return TRUE;
    }
    if (!address_allowed(uri) && !(uri && g_str_has_prefix(uri, "data:"))) {
        webkit_policy_decision_ignore(decision);
        return TRUE;
    }
    char *light = light_address(uri);
    /* Should YouTube insist on its large pages, it gets its way. */
    if (light && g_get_monotonic_time() - app.light_at > 5 * G_USEC_PER_SEC) {
        app.light_at = g_get_monotonic_time();
        webkit_policy_decision_ignore(decision);
        webkit_web_view_load_uri(app.web, light);
        g_free(light);
        return TRUE;
    }
    g_free(light);
    return FALSE;
}

static gboolean on_permission(WebKitWebView *web, WebKitPermissionRequest *request) {
    (void)web;
    webkit_permission_request_deny(request); /* No camera, no place, no messages. */
    return TRUE;
}

static void dialog_answer(bool yes) {
    if (!app.dialog) return;
    webkit_script_dialog_confirm_set_confirmed(app.dialog, yes);
    webkit_script_dialog_close(app.dialog);
    g_clear_pointer(&app.dialog, webkit_script_dialog_unref);
}

static gboolean on_dialog(WebKitWebView *web, WebKitScriptDialog *dialog) {
    (void)web;
    switch (webkit_script_dialog_get_dialog_type(dialog)) {
        case WEBKIT_SCRIPT_DIALOG_ALERT: tell("alert", webkit_script_dialog_get_message(dialog)); return TRUE;
        case WEBKIT_SCRIPT_DIALOG_CONFIRM:
            dialog_answer(false);
            app.dialog = webkit_script_dialog_ref(dialog);
            tell("confirm", webkit_script_dialog_get_message(dialog));
            return TRUE;
        case WEBKIT_SCRIPT_DIALOG_BEFORE_UNLOAD_CONFIRM: webkit_script_dialog_confirm_set_confirmed(dialog, TRUE); return TRUE;
        default: return TRUE;
    }
}

static void menu_closed(void) {
    if (!app.menu) return;
    g_clear_object(&app.menu);
    tell("closed", NULL);
}

static gboolean on_menu(WebKitWebView *web, WebKitOptionMenu *menu) {
    (void)web;
    g_clear_object(&app.menu);
    app.menu = g_object_ref(menu);
    g_signal_connect(menu, "close", G_CALLBACK(menu_closed), NULL);
    GString *list = g_string_new(NULL);
    for (guint i = 0; i < webkit_option_menu_get_n_items(menu) && list->len < SCREEN_TEXT - 200; ++i) {
        WebKitOptionMenuItem *item = webkit_option_menu_get_item(menu, i);
        char *label = g_strdelimit(g_strndup(webkit_option_menu_item_get_label(item), 120), "\n", ' ');
        /* The number, 1 for the chosen one or - for one that cannot be chosen, and the name. */
        g_string_append_printf(list, "%s%u %c %s", i ? "\n" : "", i, !webkit_option_menu_item_is_enabled(item) || webkit_option_menu_item_is_group_label(item) ? '-' :
                               webkit_option_menu_item_is_selected(item) ? '1' : '0', label);
        g_free(label);
    }
    tell("menu", list->str);
    g_string_free(list, TRUE);
    return TRUE;
}

static void key(guint keyval, guint code) {
    for (int type = WPE_EVENT_KEYBOARD_KEY_DOWN; type <= WPE_EVENT_KEYBOARD_KEY_UP; ++type) {
        WPEEvent *event = wpe_event_keyboard_new((WPEEventType)type, app.view, WPE_INPUT_SOURCE_KEYBOARD, (guint32)(g_get_monotonic_time() / 1000), 0, code, keyval);
        wpe_view_event(app.view, event);
        wpe_event_unref(event);
    }
}

static void on_message(WebKitUserContentManager *content, JSCValue *value) {
    (void)content;
    if (!jsc_value_is_string(value)) return;
    char *text = jsc_value_to_string(value);
    int x, y;
    if (strcmp(text, "enter") == 0) key(WPE_KEY_Return, 36);
    else if (strcmp(text, "heavy") == 0 || strcmp(text, "light") == 0) pictures_size(*text == 'h');
    else {
        if (sscanf(text, "target %d %d", &x, &y) == 2) {
            app.x = x;
            app.y = y;
            WPEEvent *event = wpe_event_pointer_move_new(WPE_EVENT_POINTER_MOVE, app.view, WPE_INPUT_SOURCE_MOUSE, (guint32)(g_get_monotonic_time() / 1000), 0, x, y, 0, 0);
            wpe_view_event(app.view, event);
            wpe_event_unref(event);
        }
        if (strcmp(text, "film none") == 0) pictures_size(true);
        tell(text, NULL);
    }
    g_free(text);
}

/* The full screen that a page asks for by itself. */
static gboolean on_full(WebKitWebView *web) {
    (void)web;
    app.page_full = true;
    pictures_size(false);
    tell("full", "1");
    return FALSE;
}

static gboolean on_unfull(WebKitWebView *web) {
    (void)web;
    app.page_full = false;
    pictures_size(true);
    tell("full", "0");
    return FALSE;
}

/* What pages may not load */

/* This device itself. Its services are not for pages. */
static const char rules_always[] =
    "[{\"trigger\":{\"url-filter\":\"^[a-z]+://(localhost|127\\\\.[0-9.]+|0\\\\.0\\\\.0\\\\.0|\\\\[::1?\\\\])[:/]\"},\"action\":{\"type\":\"block\"}}]";

/* Networks that live from windows over films and from ads. A short list, made for FOS TV. */
static const char *const ad_hosts[] = {
    "doubleclick.net", "googlesyndication.com", "googleadservices.com", "adnxs.com", "adsrvr.org", "taboola.com", "outbrain.com", "criteo.com", "criteo.net", "pubmatic.com",
    "rubiconproject.com", "openx.net", "popads.net", "popcash.net", "propellerads.com", "propellerclick.com", "adsterra.com", "adsterratech.com", "exoclick.com", "exosrv.com",
    "juicyads.com", "trafficjunky.net", "hilltopads.net", "clickadu.com", "onclickads.net", "onclckds.com", "ad-maven.com", "admaven.com", "monetag.com", "mgid.com", "revcontent.com",
    "adcash.com", "bidvertiser.com", "zedo.com", "yllix.com", "adskeeper.com", "highperformanceformat.com", "effectivegatecpm.com", "profitableratecpm.com", "reklamstore.com", "admatic.com.tr",
    "googletagservices.com", "2mdn.net", "adform.net", "smartadserver.com", "teads.tv", "amazon-adsystem.com", "media.net", "casalemedia.com", "indexww.com", "lijit.com", "sharethrough.com",
    "3lift.com", "triplelift.com", "gumgum.com", "yieldmo.com", "bidswitch.net", "smaato.net", "id5-sync.com", "liadm.com", "crwdcntrl.net", "bluekai.com", "demdex.net", "everesttech.net",
    "rlcdn.com", "agkn.com", "mathtag.com", "turn.com", "tapad.com", "adhood.com", "virgul.com", "admost.com", "seedtag.com", "connatix.com", "vidoomy.com", "primis.tech", "adtelligent.com"};
/* Programs that only count and follow the visitors of other sites. They cost a news page up to three seconds. */
static const char *const tracker_hosts[] = {
    "googletagmanager.com", "google-analytics.com", "connect.facebook.net", "analytics.tiktok.com", "bat.bing.com", "clarity.ms", "hotjar.com", "mc.yandex.ru", "gemius.pl", "scorecardresearch.com",
    "chartbeat.com", "chartbeat.net", "quantserve.com", "newrelic.com", "nr-data.net", "segment.com", "segment.io", "mixpanel.com", "amplitude.com", "fullstory.com", "mouseflow.com",
    "onesignal.com", "pushwoosh.com", "useinsider.com", "visilabs.net", "visilabs.com", "euromsg.com", "dengage.com", "netmera-web.com", "segmentify.com", "relateddigital.com", "cxense.com",
    "ads-twitter.com", "snap.licdn.com", "permutive.com", "krxd.net", "optimizely.com", "branch.io", "adjust.com", "appsflyer.com"};

static void filter_saved(GObject *object, GAsyncResult *result, gpointer data) {
    WebKitUserContentFilter *filter = webkit_user_content_filter_store_save_finish(WEBKIT_USER_CONTENT_FILTER_STORE(object), result, NULL);
    if (!filter) {
        fprintf(stderr, "FOS_BROWSER_RULES failed\n");
        return;
    }
    if (GPOINTER_TO_INT(data)) {
        app.ads = filter;
        if (app.block_ads) webkit_user_content_manager_add_filter(app.content, filter);
    } else {
        webkit_user_content_manager_add_filter(app.content, filter);
        webkit_user_content_filter_unref(filter);
    }
}

static void rules_load(const char *folder) {
    char *path = g_build_filename(folder, "rules", NULL);
    app.store = webkit_user_content_filter_store_new(path);
    g_free(path);
    GString *ads = g_string_new("[");
    for (size_t i = 0; i < G_N_ELEMENTS(ad_hosts) + G_N_ELEMENTS(tracker_hosts); ++i) {
        bool tracker = i >= G_N_ELEMENTS(ad_hosts);
        char **parts = g_strsplit(tracker ? tracker_hosts[i - G_N_ELEMENTS(ad_hosts)] : ad_hosts[i], ".", -1), *host = g_strjoinv("\\\\.", parts);
        g_string_append_printf(ads, "%s{\"trigger\":{\"url-filter\":\"^https?://([^/]*\\\\.)?%s[:/]\"%s},\"action\":{\"type\":\"block\"}}", i ? "," : "", host,
                               tracker ? ",\"load-type\":[\"third-party\"]" : "");
        g_free(host);
        g_strfreev(parts);
    }
    g_string_append_c(ads, ']');
    GBytes *always = g_bytes_new_static(rules_always, sizeof(rules_always) - 1), *list = g_string_free_to_bytes(ads);
    if (!g_getenv("FOS_TEST_SCREEN")) webkit_user_content_filter_store_save(app.store, "device", always, NULL, filter_saved, GINT_TO_POINTER(0));
    webkit_user_content_filter_store_save(app.store, "ads", list, NULL, filter_saved, GINT_TO_POINTER(1));
    g_bytes_unref(always);
    g_bytes_unref(list);
}

/* What FOS says */

static void pointer(int x, int y, bool held, bool change) {
    guint32 time = (guint32)(g_get_monotonic_time() / 1000);
    WPEEvent *event = change ? wpe_event_pointer_button_new(held ? WPE_EVENT_POINTER_DOWN : WPE_EVENT_POINTER_UP, app.view, WPE_INPUT_SOURCE_MOUSE, time, held ? 0 : WPE_MODIFIER_POINTER_BUTTON1,
                                                             1, x, y, held ? wpe_view_compute_press_count(app.view, x, y, 1, time) : 0) :
                               wpe_event_pointer_move_new(WPE_EVENT_POINTER_MOVE, app.view, WPE_INPUT_SOURCE_MOUSE, time, held ? WPE_MODIFIER_POINTER_BUTTON1 : 0, x, y, x - app.x, y - app.y);
    app.x = x;
    app.y = y;
    wpe_view_event(app.view, event);
    wpe_event_unref(event);
}

static void cleared(GObject *object, GAsyncResult *result, gpointer data) {
    (void)data;
    webkit_website_data_manager_clear_finish(WEBKIT_WEBSITE_DATA_MANAGER(object), result, NULL);
    tell("cleared", NULL);
}

static void act(const char *text) {
    const char *value = strchr(text, ' ');
    size_t length = value ? (size_t)(value - text) : strlen(text);
    value = value ? value + 1 : "";
#define IS(name) (length == sizeof(name) - 1 && memcmp(text, name, length) == 0)
    if (IS("open")) {
        if (address_allowed(value)) webkit_web_view_load_uri(app.web, value);
    } else if (IS("back")) webkit_web_view_go_back(app.web);
    else if (IS("forward")) webkit_web_view_go_forward(app.web);
    else if (IS("reload")) webkit_web_view_reload(app.web);
    else if (IS("stop")) webkit_web_view_stop_loading(app.web);
    else if (IS("window")) window_open();
    else if (IS("zoom")) webkit_web_view_set_zoom_level(app.web, CLAMP(atoi(value), 50, 300) / 100.0);
    else if (IS("jump") && (!strcmp(value, "left") || !strcmp(value, "right") || !strcmp(value, "up") || !strcmp(value, "down"))) move(*value);
    else if (IS("plain")) script("fos.plain()");
    else if (IS("full") || IS("toggle") || IS("play") || IS("pause") || IS("seek") || IS("to") || IS("sound")) {
        if (IS("full") && atoi(value) == 0) pictures_size(true);
        if (IS("full") && atoi(value) == 0 && app.page_full) key(WPE_KEY_Escape, 9);
        script("fos.act('%.*s', %d)", (int)length, text, atoi(value));
    } else if (IS("ads")) {
        bool block = atoi(value) != 0;
        if (block != app.block_ads && app.ads) {
            if (block) webkit_user_content_manager_add_filter(app.content, app.ads);
            else webkit_user_content_manager_remove_filter(app.content, app.ads);
        }
        app.block_ads = block;
    } else if (IS("choose") && app.menu) {
        int number = atoi(value);
        if (number >= 0) webkit_option_menu_activate_item(app.menu, (guint)number);
        if (app.menu) webkit_option_menu_close(app.menu);
        g_clear_object(&app.menu);
    } else if (IS("answer")) dialog_answer(atoi(value) != 0);
    else if (IS("visible")) {
        bool visible = atoi(value) != 0;
        wpe_view_set_visible(app.view, visible);
        if (!visible) script("fos.act('pause', 0)");
    } else if (IS("clear")) webkit_website_data_manager_clear(webkit_network_session_get_website_data_manager(app.session), WEBKIT_WEBSITE_DATA_ALL, 0, NULL, cleared, NULL);
    else if (IS("quit")) g_main_loop_quit(app.loop);
#undef IS
}

static gboolean on_packet(gint file, GIOCondition condition, gpointer data) {
    (void)condition;
    (void)data;
    static ScreenPacket packet;
    ssize_t size = recv(file, &packet, sizeof(packet) - 1, MSG_DONTWAIT);
    if (size < 0 && (errno == EAGAIN || errno == EINTR)) return G_SOURCE_CONTINUE;
    if (size < (ssize_t)SCREEN_HEAD) {
        g_main_loop_quit(app.loop); /* FOS has gone. */
        return G_SOURCE_REMOVE;
    }
    ((char *)&packet)[size] = '\0';
    switch (packet.kind) {
        case SCREEN_SHOWN: frame_shown(packet.a); break;
        case SCREEN_DO: act(packet.text); break;
        case SCREEN_POINTER: pointer(packet.a, packet.b, packet.c != 0, packet.d != 0); break;
        case SCREEN_WHEEL: {
            WPEEvent *event = wpe_event_scroll_new(app.view, WPE_INPUT_SOURCE_MOUSE, (guint32)(g_get_monotonic_time() / 1000), 0, packet.a, packet.b, TRUE, FALSE, app.x, app.y);
            wpe_view_event(app.view, event);
            wpe_event_unref(event);
            break;
        }
        case SCREEN_KEY: key((guint)packet.a, 0); break;
        case SCREEN_TYPE: {
            char *text = quoted(packet.text);
            script("fos.type(%s, %s)", text, packet.b ? "true" : "false");
            g_free(text);
            break;
        }
        default: break;
    }
    return G_SOURCE_CONTINUE;
}

static WPEDisplay *display_open(bool plain) {
    GError *error = NULL;
    glob_t cards;
    WPEDisplay *display = NULL;
    if (!plain && glob("/dev/dri/card*", 0, NULL, &cards) == 0) {
        for (size_t i = 0; i < cards.gl_pathc && !display; ++i) {
            display = wpe_display_headless_new_for_device(cards.gl_pathv[i], NULL);
            if (display && !wpe_display_connect(display, NULL)) g_clear_object(&display);
        }
        globfree(&cards);
    }
    if (display) return display;
    fprintf(stderr, "FOS_BROWSER_DISPLAY without graphics processor\n");
    display = wpe_display_headless_new();
    if (wpe_display_connect(display, &error)) return display;
    fprintf(stderr, "FOS_BROWSER_DISPLAY %s\n", error->message);
    exit(1);
}

int main(void) {
    static ScreenPacket hello;
    ssize_t size = recv(SCREEN_SOCKET, &hello, sizeof(hello) - 1, 0);
    if (size < (ssize_t)SCREEN_HEAD || hello.kind != SCREEN_HELLO || hello.d != SCREEN_PROTOCOL) {
        fprintf(stderr, "This program is a part of FOS TV and cannot run alone.\n");
        return 2;
    }
    fcntl(SCREEN_SOCKET, F_SETFD, FD_CLOEXEC);
    bool plain = strstr(hello.text, " plain") != NULL;
    hello.text[strcspn(hello.text, " ")] = '\0';
    const char *levels = g_getenv("FOS_TEST_MEDIA");
    if (levels) g_setenv("GST_DEBUG", levels, TRUE);
    const char *extra = g_getenv("FOS_TEST_ENV"); /* NAME=value */
    if (extra && strchr(extra, '=')) {
        char *name = g_strndup(extra, (gsize)(strchr(extra, '=') - extra));
        g_setenv(name, strchr(extra, '=') + 1, TRUE);
        g_free(name);
    }
    g_setenv("WEBKIT_GST_ENABLE_HLS_SUPPORT", "1", TRUE); /* Live streams, which the engine leaves out by default. */
    const char *home = g_get_home_dir(), *run = g_getenv("XDG_RUNTIME_DIR");
    char *data = g_build_filename(home, "web", NULL), *cache = g_build_filename(home, "cache", NULL), *cookies = g_build_filename(data, "cookies", NULL);
    g_mkdir_with_parents(data, 0700);
    WPEDisplay *display = display_open(plain);
    WebKitWebContext *context = webkit_web_context_new();
    webkit_web_context_set_cache_model(context, WEBKIT_CACHE_MODEL_DOCUMENT_BROWSER);
    char *sound = g_build_filename(run ? run : "/run/web", SCREEN_SOUND, NULL);
    if (g_file_test(sound, G_FILE_TEST_EXISTS)) webkit_web_context_add_path_to_sandbox(context, sound, FALSE);
    char languages[24];
    g_strlcpy(languages, hello.text[0] ? hello.text : "en", sizeof(languages));
    webkit_web_context_set_preferred_languages(context, (const char *const[]){languages, strcmp(languages, "en") ? "en" : NULL, NULL});
    app.session = webkit_network_session_new(data, cache);
    webkit_network_session_set_itp_enabled(app.session, TRUE);
    webkit_cookie_manager_set_persistent_storage(webkit_network_session_get_cookie_manager(app.session), cookies, WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);

    WebKitSettings *settings = webkit_settings_new();
    webkit_settings_set_enable_webrtc(settings, FALSE);
    webkit_settings_set_enable_media_stream(settings, FALSE);
    webkit_settings_set_enable_developer_extras(settings, FALSE);
    webkit_settings_set_enable_smooth_scrolling(settings, TRUE);
    webkit_settings_set_media_playback_requires_user_gesture(settings, FALSE);
    if (g_getenv("FOS_TEST_SCREEN")) webkit_settings_set_enable_write_console_messages_to_stdout(settings, TRUE);
    /* The same scripts for every frame, in a world that pages cannot see. */
    app.content = webkit_user_content_manager_new();
    webkit_user_content_manager_register_script_message_handler(app.content, "fos", WORLD);
    g_signal_connect(app.content, "script-message-received::fos", G_CALLBACK(on_message), NULL);
    /* The script needs the style too, for the parts of a page that the one below does not reach. */
    static const char page_style[] =
        "[data-fos-ring]{position:fixed!important;box-sizing:border-box!important;margin:0!important;padding:0!important;border:0!important;background:none!important;overflow:visible!important;"
        "pointer-events:none!important;visibility:visible!important;transform:none!important;transition:none!important;animation:none!important;max-width:none!important;max-height:none!important;"
        "min-width:0!important;min-height:0!important;outline:4px solid #ff9a2e!important;box-shadow:0 0 0 2px #000c,0 0 0 8px #000a,0 0 24px 10px #ff9a2e80!important}"
        "[data-fos-full]{position:fixed!important;inset:0!important;width:100vw!important;height:100vh!important;max-width:none!important;max-height:none!important;min-width:0!important;"
        "min-height:0!important;margin:0!important;padding:0!important;border:0!important;transform:none!important;background:#000!important;object-fit:contain!important;opacity:1!important;"
        "display:block!important;visibility:visible!important;outline:0!important;border-radius:0!important}[data-fos-full]::backdrop{display:none!important}"
        /* The page behind a film is not drawn at all. */
        "[data-fos-covered],[data-fos-covered] body{background:#000!important}[data-fos-covered] body *:not([data-fos-full]){visibility:hidden!important}";
    char *script = g_strdup_printf("const fosStyle = `%s`;\n%s", page_style, page_script);
    WebKitUserScript *page = webkit_user_script_new_for_world(script, WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, WORLD, NULL, NULL);
    webkit_user_content_manager_add_script(app.content, page);
    g_free(script);
    /*
     * Of the formats for streams, this device decodes only H.264 without the processor. A page that asks gets that answer,
     * and then sends H.264, as most sites have both. Files in other formats still play.
     */
    static const char formats[] =
        "(() => { const heavy = /vp0?[89]|av01|hev1|hvc1/i;"
        "for (const name of ['MediaSource', 'ManagedMediaSource']) { const source = window[name]; if (!source) continue;"
        "const asked = source.isTypeSupported; source.isTypeSupported = function isTypeSupported(type) { return !heavy.test(type) && asked.call(source, type); }; }"
        "const able = window.MediaCapabilities && MediaCapabilities.prototype; if (!able) return; const decoding = able.decodingInfo;"
        "able.decodingInfo = function decodingInfo(wanted) { return wanted && wanted.type === 'media-source' && wanted.video && heavy.test(wanted.video.contentType) ?"
        "Promise.resolve({ supported: false, smooth: false, powerEfficient: false }) : decoding.call(this, wanted); }; })();";
    WebKitUserScript *streams = webkit_user_script_new(formats, WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, NULL, NULL);
    webkit_user_content_manager_add_script(app.content, streams);
    /* The light pages of YouTube take the player for that of a phone and start with 360 lines. Once for each film, this makes the choice of its quality menu. */
    static const char lines[] =
        "(() => { let chosen = ''; document.addEventListener('playing', () => { const player = document.getElementById('movie_player');"
        "if (!player || !player.setPlaybackQualityRange || !player.getAvailableQualityLevels || !player.getVideoData) return;"
        "const film = player.getVideoData().video_id; if (film === chosen) return; chosen = film;"
        "const level = ['hd720', 'large'].find((name) => player.getAvailableQualityLevels().includes(name)); if (level) player.setPlaybackQualityRange(level, level); }, true); })();";
    WebKitUserScript *quality = webkit_user_script_new(lines, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, (const char *const[]){"https://m.youtube.com/*", NULL}, NULL);
    webkit_user_content_manager_add_script(app.content, quality);
    WebKitUserStyleSheet *style = webkit_user_style_sheet_new(page_style,
        WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES, WEBKIT_USER_STYLE_LEVEL_USER, NULL, NULL);
    webkit_user_content_manager_add_style_sheet(app.content, style);
    app.block_ads = true;
    rules_load(data);

    /* A page may start by itself only without sound. */
    WebKitWebsitePolicies *policies = webkit_website_policies_new_with_policies("autoplay", WEBKIT_AUTOPLAY_ALLOW_WITHOUT_SOUND, NULL);
    app.web = g_object_new(WEBKIT_TYPE_WEB_VIEW, "display", display, "web-context", context, "network-session", app.session, "settings", settings,
                           "user-content-manager", app.content, "website-policies", policies, NULL);
    app.view = webkit_web_view_get_wpe_view(app.web);
    WPE_VIEW_GET_CLASS(app.view)->render_buffer = render;
    webkit_web_view_set_background_color(app.web, &(WebKitColor){1, 1, 1, 1});
    g_signal_connect(app.web, "notify::title", G_CALLBACK(on_title), NULL);
    g_signal_connect(app.web, "notify::uri", G_CALLBACK(on_uri), NULL);
    g_signal_connect(app.web, "notify::estimated-load-progress", G_CALLBACK(on_progress), NULL);
    g_signal_connect(app.web, "load-changed", G_CALLBACK(on_load), NULL);
    g_signal_connect(app.web, "load-failed", G_CALLBACK(on_failed), NULL);
    g_signal_connect(app.web, "load-failed-with-tls-errors", G_CALLBACK(on_untrusted), NULL);
    g_signal_connect(app.web, "web-process-terminated", G_CALLBACK(on_crash), NULL);
    g_signal_connect(app.web, "decide-policy", G_CALLBACK(on_policy), NULL);
    g_signal_connect(app.web, "create", G_CALLBACK(on_window), NULL);
    g_signal_connect(app.web, "permission-request", G_CALLBACK(on_permission), NULL);
    g_signal_connect(app.web, "script-dialog", G_CALLBACK(on_dialog), NULL);
    g_signal_connect(app.web, "show-option-menu", G_CALLBACK(on_menu), NULL);
    g_signal_connect(app.web, "enter-fullscreen", G_CALLBACK(on_full), NULL);
    g_signal_connect(app.web, "leave-fullscreen", G_CALLBACK(on_unfull), NULL);

    WPEToplevel *window = wpe_view_get_toplevel(app.view);
    app.scale = CLAMP(hello.c, 50, 400) / 100.0;
    wpe_toplevel_resize(window, (int)(hello.a / app.scale + 0.5), (int)(hello.b / app.scale + 0.5));
    app.small = true;
    wpe_toplevel_scale_changed(window, 1);
    wpe_view_map(app.view);
    wpe_view_focus_in(app.view);
    app.loop = g_main_loop_new(NULL, FALSE);
    g_unix_fd_add(SCREEN_SOCKET, G_IO_IN | G_IO_HUP | G_IO_ERR, on_packet, NULL);
    put(&(ScreenPacket){.kind = SCREEN_READY}, NULL, 0);
    g_main_loop_run(app.loop);
    return 0;
}
