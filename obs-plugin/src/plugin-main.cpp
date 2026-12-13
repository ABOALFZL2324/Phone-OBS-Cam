#include <obs-module.h>
#include <windows.h>
#include <shellapi.h>
#include <string>

#include "phone-hub.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("phone-obs-cam", "en-US")

struct PhoneCamSource {
    obs_source_t* source = nullptr;
    std::string targetPhoneId = "auto";
    bool mirror = false;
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

static void* phone_cam_create(obs_data_t* settings, obs_source_t* source) {
    auto* ctx = new PhoneCamSource();
    ctx->source = source;
    obs_source_set_async_unbuffered(source, true);
    PhoneHub::Instance().RegisterSource(source, "auto", false);
    phone_cam_update(ctx, settings);
    return ctx;
}

static void phone_cam_destroy(void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    PhoneHub::Instance().UnregisterSource(ctx->source);
    delete ctx;
}

static void phone_cam_get_defaults(obs_data_t* settings) {
    obs_data_set_default_string(settings, "phone_id", "auto");
    obs_data_set_default_string(settings, "resolution", "1080p");
    obs_data_set_default_int(settings, "fps", 30);
    obs_data_set_default_bool(settings, "mirror", false);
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

static obs_properties_t* phone_cam_get_properties(void* data) {
    auto* ctx = static_cast<PhoneCamSource*>(data);
    obs_properties_t* props = obs_properties_create();

    obs_property_t* phoneList = obs_properties_add_list(
        props, "phone_id", "Phone Device", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING
    );
    obs_property_list_add_string(phoneList, "Auto (First Connected Phone)", "auto");

    auto phones = PhoneHub::Instance().GetConnectedPhones();
    for (const auto& p : phones) {
        std::string label = p.name + " (" + std::to_string(p.width) + "x" + std::to_string(p.height) + ")";
        obs_property_list_add_string(phoneList, label.c_str(), p.id.c_str());
    }

    obs_property_t* resList = obs_properties_add_list(
        props, "resolution", "Resolution", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING
    );
    obs_property_list_add_string(resList, "480p", "480p");
    obs_property_list_add_string(resList, "720p", "720p");
    obs_property_list_add_string(resList, "1080p", "1080p");
    obs_property_set_modified_callback2(resList, on_res_changed, ctx);

    obs_property_t* fpsList = obs_properties_add_list(
        props, "fps", "Frame Rate", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT
    );
    obs_property_list_add_int(fpsList, "24 fps", 24);
    obs_property_list_add_int(fpsList, "30 fps", 30);
    obs_property_list_add_int(fpsList, "60 fps", 60);
    obs_property_set_modified_callback2(fpsList, on_fps_changed, ctx);

    obs_properties_add_button(props, "btn_switch", "Switch Camera (Front / Back)", on_btn_switch_cam);
    obs_properties_add_button(props, "btn_torch", "Toggle Flash (Torch)", on_btn_torch);
    obs_properties_add_button(props, "btn_mic", "Toggle Microphone", on_btn_mic);
    obs_properties_add_button(props, "btn_focus", "Auto Focus", on_btn_autofocus);
    obs_properties_add_button(props, "btn_dim", "Toggle Dim Phone Screen", on_btn_dim);
    obs_properties_add_button(props, "btn_panel", "Open Web Control Panel (http://127.0.0.1:8765)", on_btn_open_panel);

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
