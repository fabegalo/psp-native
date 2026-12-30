// Linux and macOS window, keyboard and gamepad over SDL 3: the same image, key codes and controller layout
// as the Win32 adapter (host_window.cpp). Nothing here reaches the guest except ControllerState.
#include "host_window.hpp"
#include "host_keyboard.hpp"
#include "host_automation.hpp"
#include "psprecomp/common.hpp"
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace pspnative {
namespace {
psprecomp::Error failure(const char* what){return psprecomp::Error(std::string(what)+": "+SDL_GetError());}
// PSP_NATIVE_KEYMAP and the launcher name keys by Windows virtual-key code on every host.
unsigned virtual_key(SDL_Keycode key) {
    if(key>='0'&&key<='9')return key;
    if(key>='a'&&key<='z')return key-'a'+'A';
    if(key>=SDLK_F1&&key<=SDLK_F12)return 0x70+(key-SDLK_F1);
    if(key>=SDLK_KP_1&&key<=SDLK_KP_9)return 0x61+(key-SDLK_KP_1);
    switch(key) {
    case SDLK_BACKSPACE:return 0x08;case SDLK_TAB:return 0x09;case SDLK_RETURN:case SDLK_KP_ENTER:return 0x0D;
    case SDLK_LSHIFT:case SDLK_RSHIFT:return 0x10;case SDLK_LCTRL:case SDLK_RCTRL:return 0x11;
    case SDLK_LALT:case SDLK_RALT:return 0x12;case SDLK_PAUSE:return 0x13;case SDLK_CAPSLOCK:return 0x14;
    case SDLK_ESCAPE:return 0x1B;case SDLK_SPACE:return 0x20;case SDLK_PAGEUP:return 0x21;case SDLK_PAGEDOWN:return 0x22;
    case SDLK_END:return 0x23;case SDLK_HOME:return 0x24;case SDLK_LEFT:return 0x25;case SDLK_UP:return 0x26;
    case SDLK_RIGHT:return 0x27;case SDLK_DOWN:return 0x28;case SDLK_INSERT:return 0x2D;case SDLK_DELETE:return 0x2E;
    case SDLK_KP_0:return 0x60;case SDLK_KP_MULTIPLY:return 0x6A;case SDLK_KP_PLUS:return 0x6B;
    case SDLK_KP_MINUS:return 0x6D;case SDLK_KP_PERIOD:return 0x6E;case SDLK_KP_DIVIDE:return 0x6F;
    case SDLK_SEMICOLON:return 0xBA;case SDLK_EQUALS:return 0xBB;case SDLK_COMMA:return 0xBC;case SDLK_MINUS:return 0xBD;
    case SDLK_PERIOD:return 0xBE;case SDLK_SLASH:return 0xBF;case SDLK_GRAVE:return 0xC0;case SDLK_LEFTBRACKET:return 0xDB;
    case SDLK_BACKSLASH:return 0xDC;case SDLK_RIGHTBRACKET:return 0xDD;case SDLK_APOSTROPHE:return 0xDE;
    default:return 0;
    }
}
}
struct HostWindow::State {
    std::string title;SDL_Window* window{};SDL_Renderer* renderer{};SDL_Texture* texture{};SDL_Gamepad* gamepad{};
    HostKeyboard keyboard;mutable XInputHome pad_home;KeyMap keymap;unsigned scale{window_scale()};
    bool video{},focused{},close{},raster_toggle{};mutable bool home{};
    std::optional<HostAutomation> automation;
    std::optional<ControllerState> automated_input;
    HostAutomation::Clock::time_point next_event_poll{};
    std::vector<std::uint32_t> pixels=std::vector<std::uint32_t>(480*272);
    void draw() {
        int width{},height{};
        if(!SDL_GetRenderOutputSize(renderer,&width,&height))throw failure("SDL window size");
        const auto image=letterbox(width,height);
        const SDL_FRect area{float(image.left),float(image.top),float(image.right-image.left),float(image.bottom-image.top)};
        if(!SDL_UpdateTexture(texture,nullptr,pixels.data(),480*4)||!SDL_SetRenderDrawColor(renderer,0,0,0,255)||
           !SDL_RenderClear(renderer)||!SDL_RenderTexture(renderer,texture,nullptr,&area))throw failure("SDL frame");
        SDL_RenderPresent(renderer);
    }
    void event(const SDL_Event& e) {
        switch(e.type) {
        case SDL_EVENT_QUIT:case SDL_EVENT_WINDOW_CLOSE_REQUESTED:close=true;home=true;break;
        case SDL_EVENT_KEY_DOWN: {
            const auto key=virtual_key(e.key.key);
            if(!key)break;
            keyboard.key(key,true);
            if(e.key.repeat)break;
            if(key==keymap.keys[KeyMap::Home])home=true;
            if(key==0x77)raster_toggle=true;  // F8
            break;
        }
        case SDL_EVENT_KEY_UP:if(const auto key=virtual_key(e.key.key))keyboard.key(key,false);break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:focused=true;break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:focused=false;keyboard.release_all();pad_home.reset();break;
        case SDL_EVENT_WINDOW_EXPOSED:case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:if(texture)draw();break;
        case SDL_EVENT_GAMEPAD_ADDED:if(!gamepad)gamepad=SDL_OpenGamepad(e.gdevice.which);break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if(gamepad&&SDL_GetGamepadID(gamepad)==e.gdevice.which){SDL_CloseGamepad(gamepad);gamepad=nullptr;pad_home.reset();}
            break;
        default:break;
        }
    }
};
HostWindow::HostWindow(std::string_view console):state_(std::make_unique<State>()) {
    state_->title="psp-native | "+std::string(console)+" native session";
    if(const auto* file=std::getenv("PSP_NATIVE_INPUT_FILE");file&&*file)state_->automation.emplace(std::filesystem::path(file));
    try{if(const auto* text=std::getenv("PSP_NATIVE_KEYMAP"))state_->keymap=KeyMap::parse(text);}
    catch(const std::invalid_argument& error){throw psprecomp::Error(error.what());}
}
HostWindow::~HostWindow() {
    auto& s=*state_;
    if(s.gamepad)SDL_CloseGamepad(s.gamepad);
    if(s.texture)SDL_DestroyTexture(s.texture);
    if(s.renderer)SDL_DestroyRenderer(s.renderer);
    if(s.window)SDL_DestroyWindow(s.window);
    if(s.video)SDL_QuitSubSystem(SDL_INIT_VIDEO|SDL_INIT_GAMEPAD);
}
void HostWindow::show() {
    auto& s=*state_;
    if(s.texture)return;
    SDL_SetMainReady();
    if(!s.video){
        if(!SDL_InitSubSystem(SDL_INIT_VIDEO|SDL_INIT_GAMEPAD))throw failure("Cannot start the SDL window system");
        s.video=true;
    }
    if(!SDL_CreateWindowAndRenderer(s.title.c_str(),int(480*s.scale),int(272*s.scale),
                                    SDL_WINDOW_RESIZABLE|SDL_WINDOW_HIGH_PIXEL_DENSITY,&s.window,&s.renderer))
        throw failure("Cannot create framebuffer window");
    // Same memory layout as the Win32 adapter's 32-bit BI_RGB bitmap.
    s.texture=SDL_CreateTexture(s.renderer,SDL_PIXELFORMAT_XRGB8888,SDL_TEXTUREACCESS_STREAMING,480,272);
    if(!s.texture||!SDL_SetTextureScaleMode(s.texture,SDL_SCALEMODE_NEAREST)||
       !SDL_SetTextureBlendMode(s.texture,SDL_BLENDMODE_NONE))throw failure("Cannot create framebuffer texture");
    SDL_RaiseWindow(s.window);
}
void HostWindow::pump() {
    auto& s=*state_;
    const auto now=HostAutomation::Clock::now();
    // Kernel observations outnumber host input samples; avoid an empty event poll each time.
    if(s.video&&now>=s.next_event_poll){
        s.next_event_poll=now+std::chrono::milliseconds(1);
        SDL_Event e;while(SDL_PollEvent(&e))s.event(e);
    }
    if(s.automation){
        // An automated HOME press is latched like the keyboard's HOME key.
        const bool held=s.automated_input&&(s.automated_input->special&0x10000);
        s.automated_input=s.automation->update(now);
        if(!held&&s.automated_input&&(s.automated_input->special&0x10000))s.home=true;
    }
}
void HostWindow::present(std::span<const std::uint32_t> pixels) {
    if(pixels.size()!=480*272)throw psprecomp::Error("Invalid host framebuffer size");
    std::copy(pixels.begin(),pixels.end(),state_->pixels.begin());show();state_->draw();
}
void HostWindow::capture(const std::filesystem::path& directory) const {write_capture(directory,state_->pixels);}
bool HostWindow::take_home(){const bool value=state_->home;state_->home=false;return value;}
bool HostWindow::take_raster_toggle(){const bool value=state_->raster_toggle;state_->raster_toggle=false;return value;}
bool HostWindow::closing() const{return state_->close;}
ControllerState HostWindow::controls() const {
    auto& s=*state_;
    if(s.automated_input)return *s.automated_input;
    ControllerState result;
    if(!s.window||!s.focused)return result;
    // A down/up pair may queue during a slow GE draw; preserve the tap for one input sample.
    const auto keys=s.keyboard.sample();
    const auto& map=s.keymap.keys;
    for(unsigned i=0;i<KeyMap::buttons.size();++i)if(keys[map[i]])result.buttons|=KeyMap::buttons[i];
    if(keys[map[KeyMap::Home]])result.special|=0x10000;
    if(state_->keymap.slides(keys))result.special|=KeyMap::slider_bit;
    if(s.gamepad){
        constexpr std::pair<SDL_GamepadButton,unsigned> buttons[]={
            {SDL_GAMEPAD_BUTTON_DPAD_UP,0x0001},{SDL_GAMEPAD_BUTTON_DPAD_DOWN,0x0002},{SDL_GAMEPAD_BUTTON_DPAD_LEFT,0x0004},
            {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,0x0008},{SDL_GAMEPAD_BUTTON_START,0x0010},{SDL_GAMEPAD_BUTTON_BACK,0x0020},
            {SDL_GAMEPAD_BUTTON_RIGHT_STICK,0x0080},{SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,0x0100},{SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,0x0200},
            {SDL_GAMEPAD_BUTTON_SOUTH,0x1000},{SDL_GAMEPAD_BUTTON_EAST,0x2000},{SDL_GAMEPAD_BUTTON_WEST,0x4000},{SDL_GAMEPAD_BUTTON_NORTH,0x8000}};
        unsigned pad=0;
        for(auto [button,bit]:buttons)if(SDL_GetGamepadButton(s.gamepad,button))pad|=bit;
        if(s.pad_home.sample(pad,result))s.home=true;
        // SDL's vertical axis grows downwards; XInput's grows upwards.
        apply_gamepad(pad,SDL_GetGamepadAxis(s.gamepad,SDL_GAMEPAD_AXIS_LEFTX),-int(SDL_GetGamepadAxis(s.gamepad,SDL_GAMEPAD_AXIS_LEFTY)),result);
    }
    if(keys[map[KeyMap::AnalogLeft]]||keys[map[KeyMap::AnalogRight]])result.x=keys[map[KeyMap::AnalogLeft]]?0:255;
    if(keys[map[KeyMap::AnalogUp]]||keys[map[KeyMap::AnalogDown]])result.y=keys[map[KeyMap::AnalogUp]]?0:255;
    return result;
}
}
