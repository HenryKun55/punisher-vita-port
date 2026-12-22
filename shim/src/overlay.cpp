// The F10 settings overlay and the FPS counter, on Dear ImGui (third_party/imgui).
// Every option of settings.c is shown from its table: tabs by section, a switch,
// a list or a slider each, with keyboard, mouse and controller (D-pad + A/B).
// Events arrive on the main thread (overlay_event) and are queued; the GL
// thread drains them and draws just before the swap (overlay_render), saving
// and restoring every GL state it touches so the renderer's caches stay right.
#define GL_SILENCE_DEPRECATION
#include <SDL.h>
#if defined(__APPLE__)
#include <OpenGL/gl.h>
#else
#include <GL/gl.h>
#endif

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "backends/imgui_impl_opengl2.h"
#include "imgui.h"

extern "C" {
#include "overlay.h"
#include "settings.h"
void rt_log(const char *fmt, ...);
}

#ifndef GL_ARRAY_BUFFER_BINDING
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_ELEMENT_ARRAY_BUFFER_BINDING 0x8895
#endif
#ifndef GL_FRAMEBUFFER_BINDING
#define GL_FRAMEBUFFER 0x8D40
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_CURRENT_PROGRAM
#define GL_CURRENT_PROGRAM 0x8B8D
#endif
#ifndef GL_ACTIVE_TEXTURE
#define GL_ACTIVE_TEXTURE 0x84E0
#define GL_TEXTURE0 0x84C0
#define GL_CLIENT_ACTIVE_TEXTURE 0x84E1
#endif

extern "C" {
void glBindBuffer(GLenum, GLuint);
void glBindFramebuffer(GLenum, GLuint);
void glUseProgram(GLuint);
void glActiveTexture(GLenum);
void glClientActiveTexture(GLenum);
}

namespace {

std::atomic<bool> g_open{false};
std::mutex g_lock;
std::vector<SDL_Event> g_events;   // main thread -> GL thread
bool g_pad_back, g_pad_start;      // held, for the Back + Start toggle

bool is_input(const SDL_Event &e)
{
    switch (e.type) {
    case SDL_KEYDOWN: case SDL_KEYUP: case SDL_TEXTINPUT: case SDL_MOUSEMOTION: case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: case SDL_MOUSEWHEEL: case SDL_CONTROLLERBUTTONDOWN: case SDL_CONTROLLERBUTTONUP:
    case SDL_CONTROLLERAXISMOTION:
        return true;
    default:
        return false;
    }
}

ImGuiKey imgui_key(SDL_Keycode k)
{
    if (k >= SDLK_a && k <= SDLK_z) return (ImGuiKey)(ImGuiKey_A + (k - SDLK_a));
    if (k >= SDLK_0 && k <= SDLK_9) return (ImGuiKey)(ImGuiKey_0 + (k - SDLK_0));
    if (k >= SDLK_F1 && k <= SDLK_F12) return (ImGuiKey)(ImGuiKey_F1 + (k - SDLK_F1));
    switch (k) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_MINUS: return ImGuiKey_Minus;
    case SDLK_PERIOD: return ImGuiKey_Period;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    case SDLK_LGUI: return ImGuiKey_LeftSuper;
    case SDLK_RGUI: return ImGuiKey_RightSuper;
    default: return ImGuiKey_None;
    }
}

ImGuiKey pad_key(int b)
{
    switch (b) {
    case SDL_CONTROLLER_BUTTON_A: return ImGuiKey_GamepadFaceDown;
    case SDL_CONTROLLER_BUTTON_B: return ImGuiKey_GamepadFaceRight;
    case SDL_CONTROLLER_BUTTON_X: return ImGuiKey_GamepadFaceLeft;
    case SDL_CONTROLLER_BUTTON_Y: return ImGuiKey_GamepadFaceUp;
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return ImGuiKey_GamepadL1;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return ImGuiKey_GamepadR1;
    case SDL_CONTROLLER_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_CONTROLLER_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

void feed(ImGuiIO &io, const SDL_Event &e)
{
    switch (e.type) {
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        bool down = e.type == SDL_KEYDOWN;
        SDL_Keymod m = (SDL_Keymod)e.key.keysym.mod;
        io.AddKeyEvent(ImGuiMod_Ctrl, (m & KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (m & KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (m & KMOD_ALT) != 0);
        io.AddKeyEvent(ImGuiMod_Super, (m & KMOD_GUI) != 0);
        ImGuiKey k = imgui_key(e.key.keysym.sym);
        if (k != ImGuiKey_None)
            io.AddKeyEvent(k, down);
        break;
    }
    case SDL_TEXTINPUT:
        io.AddInputCharactersUTF8(e.text.text);
        break;
    case SDL_MOUSEMOTION:
        io.AddMousePosEvent((float)e.motion.x, (float)e.motion.y);
        break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
        int b = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1 :
                e.button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
        io.AddMousePosEvent((float)e.button.x, (float)e.button.y);
        if (b >= 0)
            io.AddMouseButtonEvent(b, e.type == SDL_MOUSEBUTTONDOWN);
        break;
    }
    case SDL_MOUSEWHEEL:
        io.AddMouseWheelEvent((float)e.wheel.x, (float)e.wheel.y);
        break;
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: {
        ImGuiKey k = pad_key(e.cbutton.button);
        if (k != ImGuiKey_None)
            io.AddKeyEvent(k, e.type == SDL_CONTROLLERBUTTONDOWN);
        break;
    }
    case SDL_CONTROLLERAXISMOTION: {
        float v = e.caxis.value / 32767.0f;
        const float dead = 0.35f;
        auto stick = [&](ImGuiKey neg, ImGuiKey pos) {
            io.AddKeyAnalogEvent(neg, v < -dead, v < -dead ? -v : 0.0f);
            io.AddKeyAnalogEvent(pos, v > dead, v > dead ? v : 0.0f);
        };
        if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX)
            stick(ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight);
        else if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY)
            stick(ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown);
        break;
    }
    default:
        break;
    }
}

// ---- the panel ----------------------------------------------------------------

bool g_inited;
int g_hovered = -1;

void style_panel()
{
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 6.0f;
    s.FrameRounding = 3.0f;
    s.GrabRounding = 3.0f;
    s.WindowPadding = ImVec2(14, 12);
    s.ItemSpacing = ImVec2(10, 7);
    s.FramePadding = ImVec2(8, 4);
    ImVec4 *c = s.Colors;
    // The game's palette: newsprint white, skull black, blood red.
    c[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.06f, 0.06f, 0.94f);
    c[ImGuiCol_Border] = ImVec4(0.55f, 0.08f, 0.08f, 0.80f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = ImVec4(0.35f, 0.04f, 0.04f, 1.0f);
    c[ImGuiCol_Tab] = ImVec4(0.18f, 0.05f, 0.05f, 1.0f);
    c[ImGuiCol_TabHovered] = ImVec4(0.55f, 0.10f, 0.10f, 1.0f);
    c[ImGuiCol_TabSelected] = ImVec4(0.45f, 0.07f, 0.07f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.16f, 0.16f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.30f, 0.12f, 0.12f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.40f, 0.10f, 0.10f, 1.0f);
    c[ImGuiCol_SliderGrab] = c[ImGuiCol_CheckMark] = ImVec4(0.85f, 0.20f, 0.20f, 1.0f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(1.0f, 0.30f, 0.30f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.30f, 0.07f, 0.07f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.55f, 0.10f, 0.10f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.70f, 0.12f, 0.12f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.40f, 0.08f, 0.08f, 1.0f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.55f, 0.10f, 0.10f, 1.0f);
    c[ImGuiCol_NavCursor] = ImVec4(1.0f, 0.85f, 0.85f, 1.0f);
}

void init_once()
{
    if (g_inited)
        return;
    g_inited = true;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;   // the panel always opens centred
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    ImFontConfig cfg;
    cfg.SizePixels = 18.0f;
    io.Fonts->AddFontDefaultVector(&cfg);
    style_panel();
    ImGui_ImplOpenGL2_Init();
    rt_log("overlay: ready (F10, or Back + Start on a controller)");
}

void option_row(int i)
{
    SettingOption *o = settings_option(i);
    ImGui::PushID(i);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(o->label);
    bool pending = settings_waits_restart(o) != 0;
    if (pending) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "(restart)");
    }
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-FLT_MIN);
    int v = settings_value(o);
    bool onoff = o->choices && o->nchoices == 2 && o->choices[0] == 0 && o->choices[1] == 1 &&
                 !strcmp(o->names[0], "Off") && !strcmp(o->names[1], "On");
    if (onoff) {
        bool b = v != 0;
        if (ImGui::Checkbox("##v", &b))
            settings_set(o, b ? 1 : 0);
    } else if (o->choices) {
        int cur = 0;
        for (int k = 0; k < o->nchoices; k++)
            if (o->choices[k] == v)
                cur = k;
        if (ImGui::BeginCombo("##v", o->names[cur])) {
            for (int k = 0; k < o->nchoices; k++) {
                bool sel = k == cur;
                if (ImGui::Selectable(o->names[k], sel))
                    settings_set(o, o->choices[k]);
                if (sel)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    } else if (o->step > 0) {
        int x = v;
        if (ImGui::SliderInt("##v", &x, o->min, o->max, "%d")) {
            x = o->min + (x - o->min + o->step / 2) / o->step * o->step;
            settings_set(o, x);
        }
    } else {
        int x = v;
        if (ImGui::InputInt("##v", &x, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue))
            settings_set(o, x);
        ImGui::SameLine();
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused())
        g_hovered = i;
    ImGui::PopID();
}

void panel(float scale)
{
    ImGuiIO &io = ImGui::GetIO();
    ImVec2 size(620.0f * scale, 470.0f * scale);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    bool open = true;
    if (!ImGui::Begin("The Punisher - port settings", &open,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                          ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::End();
        return;
    }
    g_hovered = -1;
    if (ImGui::BeginTabBar("sections")) {
        const char *done[16];
        int ndone = 0;
        for (int i = 0; i < settings_count(); i++) {
            const char *sec = settings_option(i)->section;
            if (!strcmp(sec, "Bindings"))
                continue;   /* the game's OPTIONS > CONTROLS page has them, with capture */
            bool seen = false;
            for (int k = 0; k < ndone; k++)
                seen |= !strcmp(done[k], sec);
            if (seen || ndone == 16)
                continue;
            done[ndone++] = sec;
            if (ImGui::BeginTabItem(sec)) {
                ImGui::BeginChild("rows", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 2.6f));
                if (ImGui::BeginTable("t", 2, ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.55f);
                    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.45f);
                    for (int k = 0; k < settings_count(); k++)
                        if (!strcmp(settings_option(k)->section, sec) && settings_shown(settings_option(k)))
                            option_row(k);
                    ImGui::EndTable();
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    if (g_hovered >= 0) {
        SettingOption *o = settings_option(g_hovered);
        ImGui::TextWrapped("%s%s", o->help, o->restart ? " Applies at the next start." : "");
    } else {
        ImGui::TextDisabled("F10 / Esc / B: close. Saved to %s", settings_path());
    }
    if (ImGui::Button("Defaults")) {
        for (int i = 0; i < settings_count(); i++)
            settings_set(settings_option(i), settings_option(i)->def);
    }
    ImGui::End();
    if (!open)
        overlay_set_open(0);
}

// ---- FPS counter -------------------------------------------------------------

void fps_counter()
{
    static Uint64 last, freq;
    static int frames;
    static float fps, ms;
    if (!freq) {
        freq = SDL_GetPerformanceFrequency();
        last = SDL_GetPerformanceCounter();
    }
    frames++;
    Uint64 now = SDL_GetPerformanceCounter();
    if (now - last >= freq / 2) {
        double secs = (double)(now - last) / (double)freq;
        fps = (float)(frames / secs);
        ms = (float)(secs * 1000.0 / frames);
        frames = 0;
        last = now;
    }
    if (!g_settings.show_fps)
        return;
    ImGui::SetNextWindowPos(ImVec2(8, 8));
    ImGui::SetNextWindowBgAlpha(0.45f);
    ImGui::Begin("fps", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::Text("%.0f fps  %.1f ms", fps, ms);
    ImGui::End();
}

}  // namespace

extern "C" int overlay_is_open(void) { return g_open.load(); }

extern "C" void overlay_set_open(int open)
{
    bool was = g_open.exchange(open != 0);
    if (was != (open != 0))
        rt_log("overlay: %s", open ? "open" : "closed");
}

extern "C" int overlay_event(const void *ev)
{
    const SDL_Event &e = *static_cast<const SDL_Event *>(ev);
    bool toggle = false;
    if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F10 && !e.key.repeat)
        toggle = true;
    if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F10)
        return 1;
    if (e.type == SDL_KEYUP && e.key.keysym.sym == SDLK_F10)
        return 1;
    if (e.type == SDL_CONTROLLERBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONUP) {
        bool down = e.type == SDL_CONTROLLERBUTTONDOWN;
        if (e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK)
            g_pad_back = down;
        if (e.cbutton.button == SDL_CONTROLLER_BUTTON_START)
            g_pad_start = down;
        if (down && g_pad_back && g_pad_start)
            toggle = true;
        if (down && e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE)
            toggle = true;
    }
    if (g_open && ((e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE && !e.key.repeat)))
        toggle = true;
    if (toggle) {
        overlay_set_open(!g_open.load());
        return 1;
    }
    if (!g_open || !is_input(e))
        return 0;
    std::lock_guard<std::mutex> guard(g_lock);
    if (g_events.size() < 1024)
        g_events.push_back(e);
    return 1;
}

extern "C" void overlay_render(int fb_w, int fb_h, int win_w, int win_h)
{
    bool open = g_open.load();
    if (!open && !g_settings.show_fps && !g_inited)
        return;
    if (fb_w <= 0 || fb_h <= 0 || win_w <= 0 || win_h <= 0)
        return;
    init_once();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)win_w, (float)win_h);
    io.DisplayFramebufferScale = ImVec2((float)fb_w / win_w, (float)fb_h / win_h);
    static Uint64 last;
    Uint64 now = SDL_GetPerformanceCounter();
    io.DeltaTime = last ? (float)((double)(now - last) / SDL_GetPerformanceFrequency()) : 1.0f / 60.0f;
    if (io.DeltaTime <= 0.0f)
        io.DeltaTime = 1.0f / 1000.0f;
    last = now;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        for (const SDL_Event &e : g_events)
            feed(io, e);
        g_events.clear();
    }
    io.MouseDrawCursor = open;
    // B on the controller backs out of a list, and closes the panel at its top.
    bool b_close = open && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup);

    // Panel scale: the window's height in points over 600, at least 1.
    float scale = win_h / 600.0f;
    if (scale < 1.0f)
        scale = 1.0f;
    io.FontGlobalScale = scale;

    ImGui_ImplOpenGL2_NewFrame();
    ImGui::NewFrame();
    fps_counter();
    if (open)
        panel(scale);
    ImGui::Render();
    if (b_close)
        overlay_set_open(0);

    ImDrawData *dd = ImGui::GetDrawData();
    if (!dd || dd->CmdListsCount == 0)
        return;
    GLint fbo = 0, array_buf = 0, elem_buf = 0, program = 0, active = GL_TEXTURE0, client_active = GL_TEXTURE0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &elem_buf);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE, &client_active);
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glPushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glUseProgram(0);
    for (int u = 1; u < 4; u++) {
        glActiveTexture(GL_TEXTURE0 + u);
        glDisable(GL_TEXTURE_2D);
    }
    glActiveTexture(GL_TEXTURE0);
    glClientActiveTexture(GL_TEXTURE0);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_FOG);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glMatrixMode(GL_TEXTURE);
    glPushMatrix();
    glLoadIdentity();
    ImGui_ImplOpenGL2_RenderDrawData(dd);
    glMatrixMode(GL_TEXTURE);
    glPopMatrix();
    glPopClientAttrib();
    glPopAttrib();
    glActiveTexture((GLenum)active);
    glClientActiveTexture((GLenum)client_active);
    glUseProgram((GLuint)program);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)array_buf);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)elem_buf);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fbo);
}
