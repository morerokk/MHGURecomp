// Host-only persistence regression test. No game files or live save are used.
// clang -Iruntime tests/test_settings.c runtime/config.c runtime/config_store.c -lSDL3 -o test-settings.exe
#include "config.h"
#include "menu_confirm.h"
#include "settings_locale.h"
#include <SDL3/SDL.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define set_env(key, value) _putenv_s(key, value)
#else
#define set_env(key, value) setenv(key, value, 1)
#endif

volatile uint64_t g_present_count;  // (runtime/ui.c's frame counter: config.c's model previews read it)

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb"); assert(f);
    fseek(f, 0, SEEK_END); long size = ftell(f); rewind(f);
    char *text = malloc(size + 1); assert(text);
    assert(fread(text, 1, size, f) == (size_t)size); text[size] = 0;
    fclose(f); return text;
}
#ifdef __APPLE__
// Audit the native menu against the parser, including settings absent from an existing INI.
static void test_native_settings(void) {
    for (int i = 0; i < g_nsettings; i++) {
        const ConfigSetting *setting = &g_settings[i];
        char key[64];
        snprintf(key, sizeof key, "%.*s", (int)strcspn(setting->key, "|"), setting->key);
        // These belong to Android or the standalone updater, which the Mac app does not ship.
        if (!strcmp(setting->section, "Android") || !strcmp(key, "ShowTemperature") ||
            !strcmp(key, "SwapScreens") || !strcmp(key, "Updates")) continue;
        int found = 0;
        for (int j = 0; j < g_nsetting_rows; j++) found += !strcmp(g_setting_rows[j].key, key);
        if (found != 1) fprintf(stderr, "Native setting missing or duplicated: %s\n", key);
        assert(found == 1);
    }
    for (int i = 0; i < g_nsetting_rows; i++) {
        const SettingRow *row = &g_setting_rows[i];
        const ConfigSetting *setting = config_setting(row->key);
        assert(setting && !strcmp(row->section, setting->section));
        // Mode is applied directly to the SDL window by ui_setting_changed.
        if (strcmp(row->key, "Mode")) {
            if (row->live == setting->restart) fprintf(stderr, "Native restart flag: %s\n", row->key);
            assert(row->live != setting->restart);
        }
        char help[2048];
        if (config_help(row->key, help, sizeof help)) {
            assert(!strstr(help, "Android") && !strstr(help, "Windows") && !strstr(help, "Linux"));
        }
        if (!row->choices) continue;
        char choices[1024];
        snprintf(choices, sizeof choices, "%s", row->choices);
        char *save;
        for (char *value = strtok_r(choices, "|", &save); value; value = strtok_r(NULL, "|", &save))
            assert(config_check(row->key, value));
        if (row->kind != SETTING_CHOICE || setting->kind != SET_CHOICE) continue;
        // Every parser choice must have a matching native choice (aliases need not be listed).
        snprintf(choices, sizeof choices, "%s", setting->choices);
        for (char *value = strtok_r(choices, ",", &save); value; value = strtok_r(NULL, ",", &save)) {
            value[strcspn(value, "|")] = 0;
            char native[1024], *native_save;
            snprintf(native, sizeof native, "%s", row->choices);
            bool found = false;
            for (char *v = strtok_r(native, "|", &native_save); v; v = strtok_r(NULL, "|", &native_save))
                found |= config_same_value(row->key, value, v);
            assert(found);
        }
    }
}
#endif
int main(int argc, char **argv) {
#ifdef __APPLE__
    test_native_settings();
#endif
    assert(argc == 2);
    const char *path = argv[1];
    FILE *f = fopen(path, "wb"); assert(f);
    fputs("; Keep this comment\r\n[Display]\r\nMode = Borderless Window\r\nResolution = Desktop\r\nRenderResolution = Auto\r\n"
          "AspectRatio = 21:9\r\nFOV = 1.1 ; camera comment\r\n"
          "[Performance]\r\nFPS = 60\r\nFrameRate = 60\r\n[Monster HP]\r\nQuest101 = 0.6\r\nQuest102 = 1, 2, 3, 4\r\n"
          "[Upscaler]\r\nUpscaler = FSR4\r\nMethod = SGSR2\r\n"  // (FSR 4's old line is ignored and kept like any unknown line)
          "[Future section]\r\nFutureOption = preserve-me", f);
    fclose(f);
    set_env("MHGU_CONFIG", path);
    set_env("MHGU_WINDOW", "900x600");
    set_env("MHGU_FOV", "1.6");
    set_env("MHGU_FRAMERATE", "144.5");
    Config initial = g_config;
    config_load();
    Config c = config_editable();
    assert(c.width == 0 && c.height == 0 && c.render_w == 0 && c.render_h == 0);
    assert(fabsf(c.fov - 1.1f) < 0.001f);
    assert(g_config.width == 900 && fabsf(g_config.fov - 1.6f) < 0.001f);
    assert(c.hp.quests == 2 && c.language == 0 && c.button_icons == 0);
    assert(!config_restart_required(&c)); // Raw Auto/Desktop survives environment resolution.
    assert(fabsf(config_live_fov()-1.6f)<0.001f && fabsf(config_live_fps()-144.5f)<0.001f);
    Config volume_only=c; volume_only.volume=35;
    char error[256];
    assert(config_save(&volume_only,error,sizeof error));
    assert(fabsf(config_live_fov()-1.6f)<0.001f && fabsf(config_live_fps()-144.5f)<0.001f);
    float camera_before=camera_fovy(0.5f,g_render_aspect);
    c.menu_confirm = MENU_CONFIRM_SOUTH; c.menu_scale = 170; c.fps = 120; c.fov = 1.2f; c.volume = 25; c.confirm_exit = 0; c.language = 1; c.button_icons = 2;
    c.fxaa=0; c.msaa=4; c.vsync=0; c.face_buttons=FACE_LABEL; c.background_input=0; c.mouse_sensitivity=2.5f; c.mouse_sensitivity_y=1.5f; c.mouse_invert_y=1; c.mouse_smoothing=0.5f; c.mouse_capture=MOUSE_CAPTURE_HUNT;
    assert(config_save(&c,error,sizeof error) && !config_restart_required(&c));
    assert(config_live_fps()==120 && fabsf(config_live_fov()-1.2f)<0.001f);
    assert(config_live_msaa()==4 && !config_live_vsync() && !config_live_fxaa());
    assert(config_live_face_buttons()==FACE_LABEL && !config_live_background_input());
    assert(config_live_mouse_sensitivity_y()==1.5f && config_live_mouse_invert_y()==1 && config_live_mouse_smoothing()==0.5f && config_live_mouse_capture()==MOUSE_CAPTURE_HUNT);
    assert(config_live_mouse_sensitivity()==2.5f && camera_fovy(0.5f,g_render_aspect)<camera_before);
    assert(camera_fovy(0.5f,g_render_aspect*1.002f)<camera_before && camera_fovy(0.5f,g_render_aspect*1.1f)==0.5f); // (pixel rounding)
    float aspect_was=g_render_aspect; uint32_t size_was[2]={g_render_size[0],g_render_size[1]};
    g_render_aspect=3.57778f, g_render_size[0]=426, g_render_size[1]=118; // (FSR Ultra Performance at 1280x720: 0.9% off)
    assert(camera_fovy(0.5f,426.0f/118.0f)!=0.5f && camera_fovy(0.5f,3.3f)==0.5f);
    g_render_aspect=aspect_was, g_render_size[0]=size_was[0], g_render_size[1]=size_was[1];
    assert(g_config.fps==60 && g_config.fxaa==1 && g_config.face_buttons==FACE_POSITION); // Boot snapshot is immutable.
    c.hp.quest[0] = c.hp.quest[1]; c.hp.quests = 1;
    assert(config_save(&c, error, sizeof error));
    assert(fabsf(config_audio_gain() - 0.25f) < 0.001f && !config_confirm_exit());
    assert(config_language() == 1);
    assert(!config_restart_required(&c));  // Quest overrides are live (config_live_hp), as are the factors.
    HpScale live_hp; config_live_hp(&live_hp);
    assert(live_hp.quests == 1 && live_hp.quest[0].quest == c.hp.quest[0].quest);
    c.hp.scale[2] = 3.5f; c.hp.village = 1.5f; c.village_in_hub = 0;
    assert(config_save(&c, error, sizeof error) && !config_restart_required(&c));
    config_live_hp(&live_hp);
    assert(live_hp.scale[2] == 3.5f && config_live_hp_village() == 1.5f && !config_live_village_in_hub());
    assert(!config_restart_key("1Player") && !config_restart_key("HubHP") && !config_restart_key("VillageQuestsInHub"));
    c.ldn_port = 40123; snprintf(c.ldn_join, sizeof c.ldn_join, "10.0.0.7:40124"); c.sync_small_monsters = 1;
    assert(config_save(&c, error, sizeof error) && !config_restart_required(&c));  // the next hub / search / zone
    char join[256]; config_live_ldn_join(join, sizeof join);
    assert(config_live_ldn_port() == 40123 && !strcmp(join, "10.0.0.7:40124") && config_live_sync_small_monsters());
    assert(!config_restart_key("Port") && !config_restart_key("Join") && !config_restart_key("SyncSmallMonsters"));
    c.bonus_content = 0;  // (bonus content at the next open)
    assert(config_save(&c, error, sizeof error) && !config_restart_required(&c));
    assert(!config_live_bonus_content() && !config_restart_key("BonusContent"));
    Config restored=c; restored.hp=initial.hp; // Reconstruct the loaded quest overrides, not compiled defaults.
    restored.hp.quests=2; restored.hp.quest[0].quest=101;
    for(int i=0;i<4;i++) restored.hp.quest[0].scale[i]=0.6f;
    restored.hp.quest[1]=c.hp.quest[0];
    assert(!config_restart_required(&restored));
    assert(!strcmp(settings_text(1, "Language"), "Idioma"));
    assert(!strcmp(settings_text(0, "Language"), "Language"));
    assert(!strcmp(settings_text(1, "Duplicate quest ID."), "ID de misión repetido."));
    char *text = read_file(path);
    assert(strstr(text, "; Keep this comment\r\n"));
    assert(strstr(text, "; camera comment"));
    assert(strstr(text, "FutureOption = preserve-me"));
    assert(strstr(text, "Resolution = Desktop") && strstr(text, "RenderResolution = Auto"));
    // Unchanged values keep the player's spelling; changed numbers are written short.
    assert(strstr(text, "Mode = Borderless Window\r\n") && strstr(text, "AspectRatio = 21:9\r\n"));
    assert(strstr(text, "FOV = 1.2 ; camera comment") && strstr(text, "MouseSensitivity = 2.5\r\n"));
    assert(!strstr(text, "Quest101 ="));
    assert(strstr(text, "Quest102 = 1, 2, 3, 4"));
    assert(strstr(text, "FPS = 120") && strstr(text, "FrameRate = 120"));
    assert(strstr(text, "Volume = 25") && strstr(text, "ConfirmExit = Off"));
    assert(strstr(text, "Language = Spanish") && strstr(text, "ButtonIcons = PlayStation"));
    // Invalid edits must leave both the file and the live audio setting intact.
    Config bad=c;bad.menu_confirm=3;assert(!config_save(&bad,error,sizeof error));
    bad=c;bad.menu_scale=49;assert(!config_save(&bad,error,sizeof error));
    bad.menu_scale=201;assert(!config_save(&bad,error,sizeof error));
    bad = c; bad.button_icons = 3;
    assert(!config_save(&bad, error, sizeof error));
    bad = c; bad.language = 4;  // (0-3: English, Spanish, Chinese, Korean)
    assert(!config_save(&bad, error, sizeof error));
    bad = c; bad.fov = NAN;
    assert(!config_save(&bad, error, sizeof error));
    bad = c; bad.ldn_port = 0; assert(!config_save(&bad, error, sizeof error));
    bad = c; strcpy(bad.ldn_join, "host\nFPS=30"); assert(!config_save(&bad, error, sizeof error));
    bad = c; bad.hp.quests = 2; bad.hp.quest[1] = bad.hp.quest[0];
    assert(!config_save(&bad, error, sizeof error));
    char *after = read_file(path); assert(!strcmp(text, after)); free(after);
    set_env("MHGU_CONFIG", "missing-settings-parent/settings.ini");
    bad = c; bad.volume = 90; bad.language = 0; bad.fps=30; bad.fov=2; bad.msaa=1; bad.vsync=1; bad.fxaa=1; bad.face_buttons=FACE_POSITION; bad.background_input=1; bad.mouse_sensitivity=9;
    assert(!config_save(&bad, error, sizeof error));
    assert(fabsf(config_audio_gain() - 0.25f) < 0.001f);
    assert(config_live_fps()==120 && config_live_msaa()==4 && !config_live_vsync() && !config_live_fxaa());
    assert(config_live_face_buttons()==FACE_LABEL && !config_live_background_input() && config_live_mouse_sensitivity()==2.5f);
    assert(fabsf(config_live_fov()-1.2f)<0.001f);
    assert(config_language() == 1); // Failed writes must not change the UI language.
    set_env("MHGU_CONFIG", path);
    set_env("MHGU_WINDOW", ""); set_env("MHGU_FOV", ""); set_env("MHGU_FRAMERATE", "");
    set_env("MHGU_UPSCALER", "FSR3");  // the A/B override, before it is cleared below
    g_config = initial; config_load();
    assert(g_config.upscaler_method == UPSCALER_FSR3);
    set_env("MHGU_UPSCALER", "");
    g_config = initial; config_load();
    Config loaded = config_editable();
    assert(loaded.language == 1 && config_language() == 1 && loaded.button_icons == 2);
    assert(loaded.menu_scale == 170 && loaded.menu_confirm == MENU_CONFIRM_SOUTH);
    assert(config_live_menu_confirm() == MENU_CONFIRM_SOUTH);
    assert(loaded.fps == 120 && loaded.volume == 25 && loaded.hp.quests == 1);
    assert(loaded.hp.quest[0].quest == 102 && loaded.hp.quest[0].scale[3] == 4);
    assert(loaded.width == 0 && loaded.render_w == 0);
    assert(!loaded.confirm_exit && fabsf(loaded.fov - 1.2f) < 0.001f);
    assert(!config_restart_required(&loaded));
    assert(config_live_fps()==120 && config_live_msaa()==4 && config_live_face_buttons()==FACE_LABEL);
    assert(config_restart_key("RenderResolution") && !config_restart_key("FOV"));
    assert(!config_restart_key("MSAA") && !config_restart_key("VSync") && !config_restart_key("FaceButtons"));
    assert(config_restart_key("framerate") == config_restart_key("FPS") && !config_restart_key("NoSuchKey"));
    // The menu's help: the default ini's comments, wrapped lines joined, the default last (none when empty)
    char help[2048];
    assert(config_help("FPS", help, sizeof help) && !strcmp(help, "Framerate cap\nBetween 30 and 240\nDefault: 60"));
    assert(config_help("3Players", help, sizeof help) && !strncmp(help, "Playercount-specific HP multipliers", 35));
    assert(config_help("Server", help, sizeof help) && strstr(help, " and Search Hubs shows") && !strstr(help, "Default"));
    assert(config_help("Key", help, sizeof help) && !strncmp(help, "Matchmaking key:", 16));
    assert(config_help("DrawDistance", help, sizeof help) && strstr(help, "twice as far, 0.5 half") && strstr(help, "\nBetween 0"));
    assert(!config_help("NoSuchKey", help, sizeof help));
    // A second save must not append duplicate sections or change resolved Auto settings.
    assert(config_save(&loaded, error, sizeof error));
    after = read_file(path); assert(!strcmp(text, after)); free(text); free(after);
    loaded.language = 0; loaded.button_icons = 1;
    assert(config_save(&loaded, error, sizeof error) && config_language() == 0);
    g_config = initial; config_load();
    assert(config_editable().language == 0 && config_language() == 0 && config_editable().button_icons == 1);
    bool waiting=true;
    assert(menu_release_buttons(0x41,0xf,&waiting)==0x40 && waiting);
    assert(menu_release_buttons(0x42,0xf,&waiting)==0x40 && waiting);
    assert(menu_release_buttons(0x40,0xf,&waiting)==0x40 && !waiting);
    assert(menu_release_buttons(0x42,0xf,&waiting)==0x42);
    int confirm, cancel;
    menu_confirm_buttons(MENU_CONFIRM_ORIGINAL,1,0,1,0,&confirm,&cancel);assert(confirm&&!cancel);
    menu_confirm_buttons(MENU_CONFIRM_SOUTH,1,0,0,1,&confirm,&cancel);assert(confirm&&!cancel);
    menu_confirm_buttons(MENU_CONFIRM_SOUTH,1,0,1,0,&confirm,&cancel);assert(!confirm&&cancel);
    menu_confirm_buttons(MENU_CONFIRM_EAST,0,1,0,1,&confirm,&cancel);assert(confirm&&!cancel);
    assert(menu_confirm_position(MENU_CONFIRM_SOUTH,1,0,0)==0);
    assert(menu_confirm_position(MENU_CONFIRM_SOUTH,1,0,1)==1);
    Config fsr_config=config_editable();
    assert(config_defaults().sync_small_monsters==1);
    assert(config_defaults().share_urgent==1);
    assert(config_defaults().share_deviant==1);
    assert(config_defaults().shader_prewarm==1);
    assert(config_defaults().loading_indicator==1);
    assert(config_defaults().draw_distance==1.0f);
    {  // [Performance] VSync: Off / On (Low latency) / Smooth, old On/Off spellings still read; live
        assert(config_defaults().vsync==VSYNC_LOW_LATENCY);
        const ConfigSetting *vs=config_setting("VSync");
        Config t=config_defaults(); char v[32];
        assert(vs && !vs->restart);
        assert(config_parse(vs,"Smooth",&t) && t.vsync==VSYNC_SMOOTH); config_format(vs,&t,v,sizeof v); assert(!strcmp(v,"Smooth"));
        assert(config_parse(vs,"low latency",&t) && t.vsync==VSYNC_LOW_LATENCY); config_format(vs,&t,v,sizeof v); assert(!strcmp(v,"On"));
        assert(config_parse(vs,"off",&t) && t.vsync==VSYNC_OFF && config_parse(vs,"1",&t) && t.vsync==VSYNC_LOW_LATENCY);
        assert(config_parse(vs,"true",&t) && t.vsync==VSYNC_LOW_LATENCY && !config_parse(vs,"maybe",&t));
        Config live=config_editable(); live.vsync=VSYNC_SMOOTH;
        assert(config_save(&live,error,sizeof error) && config_live_vsync()==VSYNC_SMOOTH && !config_restart_required(&live));
        live.vsync=VSYNC_LOW_LATENCY; assert(config_save(&live,error,sizeof error) && config_live_vsync()==VSYNC_LOW_LATENCY);
    }
    {  // [Graphics] AnisotropicFiltering: Off..16x, other spellings, nothing in between; live, no restart
        assert(config_defaults().aniso==1);
        const ConfigSetting *af=config_setting("AnisotropicFiltering");
        Config t=config_defaults(); char v[32];
        assert(af && config_setting("AF")==af && !af->restart);
        assert(config_parse(af,"8x",&t) && t.aniso==8 && config_parse(af,"16",&t) && t.aniso==16);
        config_format(af,&t,v,sizeof v); assert(!strcmp(v,"16x"));
        assert(config_parse(af,"Off",&t) && t.aniso==1); config_format(af,&t,v,sizeof v); assert(!strcmp(v,"Off"));
        assert(!config_parse(af,"3x",&t) && !config_parse(af,"32x",&t));
        Config live=config_editable(); live.aniso=4; assert(config_save(&live,error,sizeof error) && config_live_aniso()==4);
        assert(!config_restart_required(&live));
        live.aniso=1; assert(config_save(&live,error,sizeof error) && config_live_aniso()==1);
    }
    assert(config_defaults().mute_in_background==0);
    assert(config_defaults().combo_window==COMBO_LENIENT);
    assert(config_defaults().fxaa_mode==FXAA_ORIGINAL);
    fsr_config.fsr=1;fsr_config.fsr_quality=FSR_BALANCED;fsr_config.upscaler_method=UPSCALER_SGSR2;
    fsr_config.fsr_sharpness=.65f;fsr_config.fsr_objmotion=0;fsr_config.fsr_reactive=.35f;fsr_config.fsr_animsurf=0;
    fsr_config.msaa=8;fsr_config.fxaa=1;
    assert(config_save(&fsr_config,error,sizeof error));assert(config_restart_required(&fsr_config));
    text = read_file(path);
    assert(strstr(text, "Sharpness = 0.65\r\n") && strstr(text, "Reactive = 0.35\r\n") && strstr(text, "Upscaler = FSR4\r\n") &&
           strstr(text, "Method = SGSR2\r\n"));
    free(text);
    g_config=initial;config_load();Config fsr_saved=config_editable();
    assert(fsr_saved.fsr && fsr_saved.fsr_quality==FSR_BALANCED && fsr_saved.upscaler_method==UPSCALER_SGSR2);
    assert(config_restart_key("Method"));
    assert(fabsf(fsr_saved.fsr_sharpness-.65f)<.001f && fabsf(fsr_saved.fsr_reactive-.35f)<.001f);
    assert(!fsr_saved.fsr_objmotion && !fsr_saved.fsr_animsurf);
    assert(config_live_msaa()==1 && config_live_fxaa()==0);
    fsr_saved.volume=37;assert(config_save(&fsr_saved,error,sizeof error));
    assert(config_editable().msaa==8 && config_editable().fxaa==1);
    assert(config_live_msaa()==1 && config_live_fxaa()==0); // Saving cannot undo FSR's AA override.
    assert(fabsf(config_live_fsr_sharpness()-.65f)<.001f && fabsf(config_live_fsr_reactive()-.35f)<.001f);
    fsr_saved.fsr_sharpness=.2f;fsr_saved.fsr_reactive=.5f;  // Sharpness and Reactive: live at the Save, no restart
    assert(config_save(&fsr_saved,error,sizeof error) && !config_restart_required(&fsr_saved));
    assert(fabsf(config_live_fsr_sharpness()-.2f)<.001f && fabsf(config_live_fsr_reactive()-.5f)<.001f);
    assert(!config_restart_key("Sharpness") && !config_restart_key("Reactive"));
    bad=fsr_saved;bad.upscaler_method=7;assert(!config_save(&bad,error,sizeof error));
    bad=fsr_saved;bad.fsr_quality=5;assert(!config_save(&bad,error,sizeof error));
    bad=fsr_saved;bad.fsr_sharpness=NAN;assert(!config_save(&bad,error,sizeof error));
    bad=fsr_saved;bad.fsr_reactive=1.1f;assert(!config_save(&bad,error,sizeof error));
    bad=fsr_saved;bad.fsr_objmotion=2;assert(!config_save(&bad,error,sizeof error));
    fsr_saved.hp.quests=HP_QUESTS_MAX;
    for(int i=0;i<HP_QUESTS_MAX;i++){fsr_saved.hp.quest[i].quest=50000+i;for(int j=0;j<4;j++)fsr_saved.hp.quest[i].scale[j]=1;}
    for(int quality=FSR_NATIVE;quality<=FSR_ULTRA_PERFORMANCE;quality++){
        fsr_saved.fsr_quality=quality;assert(config_save(&fsr_saved,error,sizeof error));
        g_config=initial;config_load();assert(config_editable().fsr_quality==quality);
        assert(config_editable().hp.quests==HP_QUESTS_MAX && config_editable().hp.quest[255].quest==50255);
    }
    fsr_saved.fsr=0;assert(config_save(&fsr_saved,error,sizeof error));
    assert(config_live_msaa()==1 && config_live_fxaa()==0); // Remains active until restart.
    g_config=initial;config_load();assert(config_live_msaa()==8 && config_live_fxaa()==1);
    // [Keybinds]: SDL's key names, the mouse's, Comma for ','; up to two or None; the recomp's own keys refused
    Config keys = config_editable();
    assert(keys.binds[BIND_X][0] == KEY_MOUSE + SDL_BUTTON_LEFT && keys.binds[BIND_PLUS][1] == SDL_SCANCODE_KP_ENTER);
    assert(config_live_bind(BIND_MOVE_UP, 0) == SDL_SCANCODE_W && config_live_bind(BIND_A, 0) == KEY_MOUSE + SDL_BUTTON_RIGHT);
    const ConfigSetting *bind_b = config_bind_setting(BIND_B);
    assert(bind_b && !strcmp(bind_b->key, "B") && config_setting("leftstickclick") == config_bind_setting(BIND_LSTICK));
    char value[256];
    assert(config_parse(bind_b, " comma ,Mouse 5", &keys) && keys.binds[BIND_B][0] == SDL_SCANCODE_COMMA &&
           keys.binds[BIND_B][1] == KEY_MOUSE + SDL_BUTTON_X2);
    config_format(bind_b, &keys, value, sizeof value); assert(!strcmp(value, "Comma, Mouse 5"));
    {  // the wheel: a key of its own, on the item bar by default
        Config wheel = keys;
        assert(config_editable().binds[BIND_ITEM_LEFT][0] == KEY_WHEEL_UP && !config_editable().binds[BIND_ITEM_LEFT][1]);
        assert(config_editable().binds[BIND_ITEM_RIGHT][0] == KEY_WHEEL_DOWN);
        assert(config_editable().binds[BIND_Y][1] == KEY_MOUSE + SDL_BUTTON_MIDDLE);
        assert(config_setting("itemleft") == config_bind_setting(BIND_ITEM_LEFT));
        assert(config_parse(bind_b, "wheel down, Mouse 4", &wheel) && wheel.binds[BIND_B][0] == KEY_WHEEL_DOWN &&
               wheel.binds[BIND_B][1] == KEY_MOUSE + SDL_BUTTON_X1);
        config_format(bind_b, &wheel, value, sizeof value); assert(!strcmp(value, "Wheel Down, Mouse 4"));
    }
    Config parsed = keys;
    assert(!config_parse(bind_b, "F12", &keys) && !config_parse(bind_b, "Escape", &keys) && !config_parse(bind_b, ",", &keys));
    assert(!config_parse(bind_b, "A, B, C", &keys) && !config_parse(bind_b, "NoSuchKey", &keys));
    assert(!memcmp(keys.binds, parsed.binds, sizeof keys.binds));  // (a value it doesn't take leaves the keys alone)
    assert(config_parse(bind_b, "None", &keys) && !keys.binds[BIND_B][0] && !keys.binds[BIND_B][1]);
    config_format(bind_b, &keys, value, sizeof value); assert(!strcmp(value, "None"));
    keys.binds[BIND_B][0] = SDL_SCANCODE_F;
    assert(config_save(&keys, error, sizeof error) && config_live_bind(BIND_B, 0) == SDL_SCANCODE_F);
    // A mod's keys for a row (forge_input_setKeybind): over the settings' while set, the settings' kept; NULL: theirs again
    int mod_keys[BIND_KEYS] = {0};
    assert(!config_parse_keys("F12", mod_keys) && !config_parse_keys("A, B, C", mod_keys));
    assert(config_parse_keys("Left Ctrl, Q", mod_keys) && mod_keys[0] == SDL_SCANCODE_LCTRL && mod_keys[1] == SDL_SCANCODE_Q);
    config_format_keys(mod_keys, value, sizeof value); assert(!strcmp(value, "Left Ctrl, Q"));
    assert(!config_mod_bound(BIND_B));
    config_mod_bind(BIND_B, mod_keys);
    assert(config_mod_bound(BIND_B) && config_live_bind(BIND_B, 1) == SDL_SCANCODE_Q && config_player_bind(BIND_B, 0) == SDL_SCANCODE_F);
    config_mod_bind(BIND_B, NULL);
    assert(!config_mod_bound(BIND_B) && config_live_bind(BIND_B, 0) == SDL_SCANCODE_F);
    text = read_file(path);
    // (the section added to the file has the platform's line ends)
    assert((strstr(text, "\nB = F\r\n") || strstr(text, "\nB = F\n")) && strstr(text, "\nPlus = Return, Keypad Enter"));
    free(text);
    bad = keys; bad.binds[BIND_A][1] = SDL_SCANCODE_F1; assert(!config_save(&bad, error, sizeof error));
    bad = keys; bad.binds[BIND_A][1] = KEY_MOUSE + 9; assert(!config_save(&bad, error, sizeof error));
    g_config = initial; config_load();
    assert(config_editable().binds[BIND_B][0] == SDL_SCANCODE_F && !config_editable().binds[BIND_B][1]);
    assert(config_editable().binds[BIND_RSTICK][1] == SDL_SCANCODE_RALT);
    remove(path);
    // A new player (no file yet): the menu in the system's language, when the menu has it, written to the new file;
    // a file that is there keeps its own (English above, with no Language line)
    const char *const locales[][2] = {{"ko-KR", "\nLanguage = 한국어"}, {"zh_TW", "\nLanguage = 中文"},
                                      {"es", "\nLanguage = Spanish"}, {"fr-FR", "\nLanguage = English"}};
    for (int i = 0; i < 4; i++) {
        set_env("MHGU_LOCALE", locales[i][0]);
        g_config = initial; config_load();
        text = read_file(path);
        const char *at = strstr(text, locales[i][1]);  // (the platform's line ends)
        assert(g_config.language == (i == 3 ? 0 : 3 - i) && at && strchr("\r\n", at[strlen(locales[i][1])]));
        free(text);
        g_config = initial; config_load();  // (the file now there: what it says)
        assert(g_config.language == (i == 3 ? 0 : 3 - i));
        remove(path);
    }
#ifdef __APPLE__
    // Native controls save immediately: Smooth is live; crossplay is saved for the next launch.
    g_config = initial; config_load();
    assert(config_set("VSync", "Smooth") && g_config.vsync == VSYNC_SMOOTH && config_live_vsync() == VSYNC_SMOOTH);
    assert(!config_restart_pending(NULL));
    assert(config_set("Sharpness", "0.4") && fabsf(config_live_fsr_sharpness() - 0.4f) < 0.001f);
    assert(config_set("Reactive", "0.5") && fabsf(config_live_fsr_reactive() - 0.5f) < 0.001f);
    assert(config_set("Port", "39501") && config_live_ldn_port() == 39501);
    assert(config_set("SyncSmallMonsters", "Off") && !g_config.sync_small_monsters);
    assert(config_set("BonusContent", "Off") && !g_config.bonus_content);
    assert(config_set("RyuServe", "On") && !g_config.ldn_ryu_serve && config_editable().ldn_ryu_serve);
    assert(config_restart_pending("RyuServe"));
    g_config = initial; config_load();
    assert(g_config.vsync == VSYNC_SMOOTH && g_config.ldn_ryu_serve && !config_restart_pending(NULL));
    remove(path);
#endif
    puts("PASS: INI round trip, Auto/Desktop, environment overrides, comments/unknown keys, duplicate aliases, quest removal, invalid input, atomic write failure, live volume and English/Spanish, icons, hot settings, keybinds and restart classification, a new player's menu language.");
    return 0;
}
