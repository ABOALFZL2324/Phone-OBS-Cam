#include <obs-module.h>
#include <windows.h>
#include <shellapi.h>
#include <string>
#include <cstdio>

#include "phone-hub.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("phone-obs-cam", "en-US")

struct PhoneCamSource {
    obs_source_t* source = nullptr;
    std::string targetPhoneId = "auto";
    bool mirror = false;
    obs_hotkey_id hkZoomIn = OBS_INVALID_HOTKEY_ID;
    obs_hotkey_id hkZoomOut = OBS_INVALID_HOTKEY_ID;
    obs_hotkey_id hkTorch = OBS_INVALID_HOTKEY_ID;
    obs_hotkey_id hkFocus = OBS_INVALID_HOTKEY_ID;
    obs_hotkey_id hkSwitch = OBS_INVALID_HOTKEY_ID;
    obs_hotkey_id hkMic = OBS_INVALID_HOTKEY_ID;
    obs_hotkey_id hkDim = OBS_INVALID_HOTKEY_ID;
};

static const char* phone_cam_get_name(void* unused) {
    UNUSED_PARAMETER(unused);
    return "Phone OBS Cam";
}

static void phone_cam_update(void* data, obs_data_t* settings) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    const char* pid = obs_data_get_string(settings, "phone_id");
    ctx->targetPhoneId = (pid && *pid) ? pid : "auto";
    ctx->mirror = obs_data_get_bool(settings, "mirror");
    PhoneHub::Instance().UpdateSource(ctx->source, ctx->targetPhoneId, ctx->mirror);
}

static void hk_action(void* data, obs_hotkey_id, obs_hotkey_t*, bool pressed, const char* action) {
    if (!pressed) return;
    auto* ctx = static_cast<PhoneCamSource*>(data);
    std::string cmd = std::string("{\"action\":\"") + action + "\",\"value\":true}";
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, cmd);
}

static void* phone_cam_create(obs_data_t* settings, obs_source_t* source) {
    auto* ctx = new PhoneCamSource();
    ctx->source = source;
    obs_source_set_async_unbuffered(source, true);
    PhoneHub::Instance().RegisterSource(source, "auto", false);
    phone_cam_update(ctx, settings);

    ctx->hkZoomIn = obs_hotkey_register_source(source, "phone_cam_zoom_in", "Zoom In (+)",
        [](void* d, obs_hotkey_id id, obs_hotkey_t* hk, bool p) { hk_action(d, id, hk, p, "zoom_in"); }, ctx);
    ctx->hkZoomOut = obs_hotkey_register_source(source, "phone_cam_zoom_out", "Zoom Out (-)",
        [](void* d, obs_hotkey_id id, obs_hotkey_t* hk, bool p) { hk_action(d, id, hk, p, "zoom_out"); }, ctx);
    ctx->hkTorch = obs_hotkey_register_source(source, "phone_cam_torch", "Toggle Flash",
        [](void* d, obs_hotkey_id id, obs_hotkey_t* hk, bool p) { hk_action(d, id, hk, p, "toggle_torch"); }, ctx);
    ctx->hkFocus = obs_hotkey_register_source(source, "phone_cam_focus", "Auto Focus",
        [](void* d, obs_hotkey_id id, obs_hotkey_t* hk, bool p) { hk_action(d, id, hk, p, "auto_focus"); }, ctx);
    ctx->hkSwitch = obs_hotkey_register_source(source, "phone_cam_switch", "Switch Camera",
        [](void* d, obs_hotkey_id id, obs_hotkey_t* hk, bool p) { hk_action(d, id, hk, p, "switch_camera"); }, ctx);
    ctx->hkMic = obs_hotkey_register_source(source, "phone_cam_mic", "Toggle Microphone",
        [](void* d, obs_hotkey_id id, obs_hotkey_t* hk, bool p) { hk_action(d, id, hk, p, "toggle_mic"); }, ctx);
    ctx->hkDim = obs_hotkey_register_source(source, "phone_cam_dim", "Toggle Dim Screen",
        [](void* d, obs_hotkey_id id, obs_hotkey_t* hk, bool p) { hk_action(d, id, hk, p, "toggle_dim"); }, ctx);

    return ctx;
}

static void phone_cam_destroy(void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    if (ctx->hkZoomIn != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(ctx->hkZoomIn);
    if (ctx->hkZoomOut != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(ctx->hkZoomOut);
    if (ctx->hkTorch != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(ctx->hkTorch);
    if (ctx->hkFocus != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(ctx->hkFocus);
    if (ctx->hkSwitch != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(ctx->hkSwitch);
    if (ctx->hkMic != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(ctx->hkMic);
    if (ctx->hkDim != OBS_INVALID_HOTKEY_ID) obs_hotkey_unregister(ctx->hkDim);
    PhoneHub::Instance().UnregisterSource(ctx->source);
    delete ctx;
}

static void phone_cam_get_defaults(obs_data_t* settings) {
    obs_data_set_default_string(settings, "phone_id", "auto");
    obs_data_set_default_string(settings, "resolution", "1080p");
    obs_data_set_default_int(settings, "fps", 30);
    obs_data_set_default_bool(settings, "mirror", false);
    obs_data_set_default_double(settings, "zoom", 1.0);
    obs_data_set_default_int(settings, "exposure", 0);
}

static void populate_phone_list(obs_property_t* phoneList) {
    obs_property_list_clear(phoneList);
    obs_property_list_add_string(phoneList, "Auto (اولین گوشی متصل / First Connected)", "auto");
    auto phones = PhoneHub::Instance().GetConnectedPhones();
    for (const auto& p : phones) {
        std::string label = p.name + " (" + std::to_string(p.width) + "x" + std::to_string(p.height) + ")";
        obs_property_list_add_string(phoneList, label.c_str(), p.id.c_str());
    }
}

static bool on_btn_refresh_phones(obs_properties_t* props, obs_property_t*, void*) {
    obs_property_t* phoneList = obs_properties_get(props, "phone_id");
    if (phoneList) {
        populate_phone_list(phoneList);
    }
    return true;
}

static bool on_btn_switch_cam(obs_properties_t*, obs_property_t*, void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, "{\"action\":\"switch_camera\",\"value\":true}");
    return false;
}

static bool on_btn_torch(obs_properties_t*, obs_property_t*, void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, "{\"action\":\"toggle_torch\",\"value\":true}");
    return false;
}

static bool on_btn_mic(obs_properties_t*, obs_property_t*, void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, "{\"action\":\"toggle_mic\",\"value\":true}");
    return false;
}

static bool on_btn_dim(obs_properties_t*, obs_property_t*, void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, "{\"action\":\"toggle_dim\",\"value\":true}");
    return false;
}

static bool on_btn_autofocus(obs_properties_t*, obs_property_t*, void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, "{\"action\":\"auto_focus\",\"value\":true}");
    return false;
}

static bool on_btn_zoom_in(obs_properties_t*, obs_property_t*, void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, "{\"action\":\"zoom_in\",\"value\":true}");
    return false;
}

static bool on_btn_zoom_out(obs_properties_t*, obs_property_t*, void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, "{\"action\":\"zoom_out\",\"value\":true}");
    return false;
}

static bool on_btn_open_panel(obs_properties_t*, obs_property_t*, void*) {
    ShellExecuteA(nullptr, "open", "http://127.0.0.1:8765", nullptr, nullptr, SW_SHOWNORMAL);
    return false;
}

static bool on_res_changed(void* data, obs_properties_t*, obs_property_t*, obs_data_t* settings) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    const char* res = obs_data_get_string(settings, "resolution");
    if (res && *res) {
        std::string cmd = std::string("{\"action\":\"set_resolution\",\"value\":\"") + res + "\"}";
        PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, cmd);
    }
    return false;
}

static bool on_fps_changed(void* data, obs_properties_t*, obs_property_t*, obs_data_t* settings) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    long long fps = obs_data_get_int(settings, "fps");
    if (fps > 0) {
        std::string cmd = "{\"action\":\"set_fps\",\"value\":" + std::to_string(fps) + "}";
        PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, cmd);
    }
    return false;
}

static bool on_zoom_changed(void* data, obs_properties_t*, obs_property_t*, obs_data_t* settings) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    double zoom = obs_data_get_double(settings, "zoom");
    char buf[96];
    std::snprintf(buf, sizeof(buf), "{\"action\":\"set_zoom\",\"value\":%.2f}", zoom);
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, buf);
    return false;
}

static bool on_exposure_changed(void* data, obs_properties_t*, obs_property_t*, obs_data_t* settings) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    long long exp = obs_data_get_int(settings, "exposure");
    std::string cmd = "{\"action\":\"set_exposure\",\"value\":" + std::to_string(exp) + "}";
    PhoneHub::Instance().SendControlCommand(ctx->targetPhoneId, cmd);
    return false;
}

static obs_properties_t* phone_cam_get_properties(void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    obs_properties_t* props = obs_properties_create();

    // Group 1: Connection & Phone Selection
    obs_properties_t* connGroup = obs_properties_create();
    obs_property_t* phoneList = obs_properties_add_list(
        connGroup, "phone_id", "انتخاب گوشی / Phone Device",
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING
    );
    populate_phone_list(phoneList);
    obs_properties_add_button(connGroup, "btn_refresh", "🔄 رفرش لیست گوشی‌ها / Refresh Phones", on_btn_refresh_phones);
    obs_properties_add_group(props, "grp_conn", "📱 اتصال و انتخاب گوشی (Connection)", OBS_GROUP_NORMAL, connGroup);

    // Group 2: Video Quality & Orientation
    obs_properties_t* videoGroup = obs_properties_create();
    obs_property_t* resList = obs_properties_add_list(
        videoGroup, "resolution", "رزولوشن / Resolution",
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING
    );
    obs_property_list_add_string(resList, "480p (سریع‌تر)", "480p");
    obs_property_list_add_string(resList, "720p (متعادل و کم‌تاخیر)", "720p");
    obs_property_list_add_string(resList, "1080p (Full HD)", "1080p");
    obs_property_set_modified_callback2(resList, on_res_changed, ctx);

    obs_property_t* fpsList = obs_properties_add_list(
        videoGroup, "fps", "فریم‌ریت / Frame Rate",
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT
    );
    obs_property_list_add_int(fpsList, "24 fps", 24);
    obs_property_list_add_int(fpsList, "30 fps", 30);
    obs_property_list_add_int(fpsList, "60 fps", 60);
    obs_property_set_modified_callback2(fpsList, on_fps_changed, ctx);

    obs_properties_add_bool(videoGroup, "mirror", "آینه‌ای کردن تصویر / Mirror Horizontal");
    obs_properties_add_group(props, "grp_video", "🎥 کیفیت و تصویر (Video & Mirror)", OBS_GROUP_NORMAL, videoGroup);

    // Group 3: Lens, Zoom & Exposure
    obs_properties_t* lensGroup = obs_properties_create();
    obs_property_t* zoomProp = obs_properties_add_float_slider(
        lensGroup, "zoom", "زوم دوربین / Zoom (x)", 1.0, 4.0, 0.1
    );
    obs_property_set_modified_callback2(zoomProp, on_zoom_changed, ctx);

    obs_property_t* expProp = obs_properties_add_int_slider(
        lensGroup, "exposure", "روشنایی / Exposure", -4, 4, 1
    );
    obs_property_set_modified_callback2(expProp, on_exposure_changed, ctx);

    obs_properties_add_button(lensGroup, "btn_zoom_in", "🔍+ زوم این / Zoom In", on_btn_zoom_in);
    obs_properties_add_button(lensGroup, "btn_zoom_out", "🔍- زوم اوت / Zoom Out", on_btn_zoom_out);
    obs_properties_add_button(lensGroup, "btn_switch", "🔄 تغییر دوربین جلو و عقب / Switch Camera", on_btn_switch_cam);
    obs_properties_add_button(lensGroup, "btn_torch", "🔦 روشن/خاموش فلاش / Toggle Flash", on_btn_torch);
    obs_properties_add_button(lensGroup, "btn_focus", "🎯 فوکوس خودکار / Auto Focus", on_btn_autofocus);
    obs_properties_add_group(props, "grp_lens", "🔍 لنز، زوم و نور (Lens & Lighting)", OBS_GROUP_NORMAL, lensGroup);

    // Group 4: Audio, Screen & Web Panel
    obs_properties_t* extraGroup = obs_properties_create();
    obs_properties_add_button(extraGroup, "btn_mic", "🎙️ قطع/وصل میکروفون گوشی / Toggle Mic", on_btn_mic);
    obs_properties_add_button(extraGroup, "btn_dim", "🌙 تیره کردن صفحه گوشی / Toggle Dim Screen", on_btn_dim);
    obs_properties_add_button(extraGroup, "btn_panel", "🌐 باز کردن پنل کنترل وب / Open Web Panel", on_btn_open_panel);
    obs_properties_add_text(
        extraGroup,
        "dock_guide",
        "📌 راهنمای نوار ابزار سریع داخل OBS (Custom Dock):\n"
        "منوی Docks > Custom Browser Docks... را باز کنید، یک نام بنویسید و آدرس زیر را وارد کنید:\n"
        "http://127.0.0.1:8765/dock",
        OBS_TEXT_INFO
    );
    obs_properties_add_group(props, "grp_extra", "⚙️ صدا، صفحه و پنل وب (Audio & Controls)", OBS_GROUP_NORMAL, extraGroup);

    return props;
}

static struct obs_source_info phone_cam_source_info = {};

bool obs_module_load(void) {
    phone_cam_source_info.id = "phone_obs_cam";
    phone_cam_source_info.type = OBS_SOURCE_TYPE_INPUT;
    phone_cam_source_info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO;
    phone_cam_source_info.get_name = phone_cam_get_name;
    phone_cam_source_info.create = phone_cam_create;
    phone_cam_source_info.destroy = phone_cam_destroy;
    phone_cam_source_info.update = phone_cam_update;
    phone_cam_source_info.get_defaults = phone_cam_get_defaults;
    phone_cam_source_info.get_properties = phone_cam_get_properties;

    obs_register_source(&phone_cam_source_info);
    PhoneHub::Instance().Start();
    blog(LOG_INFO, "[phone-obs-cam] Plugin loaded successfully (TCP :8766, HTTP :8765, UDP :8767)");
    return true;
}

void obs_module_unload(void) {
    PhoneHub::Instance().Stop();
    blog(LOG_INFO, "[phone-obs-cam] Plugin unloaded");
}
