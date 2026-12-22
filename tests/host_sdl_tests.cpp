// The Linux/macOS host window with a real SDL window and renderer: image, key codes, focus loss and closing.
#include "host_window.hpp"
#include "psprecomp/common.hpp"
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>
#include <vector>

namespace {
void require(bool value,const char* what){if(!value)throw psprecomp::Error(what);}
void key(SDL_Keycode code,bool down){
    SDL_Event event{};event.type=down?SDL_EVENT_KEY_DOWN:SDL_EVENT_KEY_UP;event.key.key=code;event.key.down=down;
    require(SDL_PushEvent(&event),"Cannot queue a key");
}
void pump(pspnative::HostWindow& window){std::this_thread::sleep_for(std::chrono::milliseconds(2));window.pump();}
void focus(bool gained){
    SDL_Event event{};event.type=gained?SDL_EVENT_WINDOW_FOCUS_GAINED:SDL_EVENT_WINDOW_FOCUS_LOST;
    require(SDL_PushEvent(&event),"Cannot queue a focus change");
}
}
int main() try {
    const auto directory=std::filesystem::temp_directory_path()/("psp-host-sdl-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(directory);
    {
        pspnative::HostWindow window;
        std::vector<std::uint32_t> pixels(480*272);
        for(std::size_t i=0;i<pixels.size();++i)pixels[i]=std::uint32_t(i)&0xffffffu;
        window.present(pixels);pump(window);window.present(pixels);
        window.capture(directory);
        const auto file=std::filesystem::directory_iterator(directory)->path();
        std::ifstream stream(file,std::ios::binary);
        const std::vector<char> bitmap((std::istreambuf_iterator<char>(stream)),{});
        require(bitmap.size()==54+480*272*4&&bitmap[0]=='B'&&bitmap[1]=='M',"The captured frame is not a 480x272 bitmap");
        focus(true);key(SDLK_RIGHT,true);pump(window);
        require(window.controls().buttons==0x0020,"The right arrow is not the PSP's right button");
        // A press and release between two samples still reaches the software once.
        key(SDLK_RIGHT,false);pump(window);(void)window.controls();
        require(!window.controls().buttons,"A released key stayed pressed");
        key(SDLK_RIGHT,true);key(SDLK_RIGHT,false);pump(window);
        require(window.controls().buttons==0x0020&&!window.controls().buttons,"A short tap was lost or repeated");
        key(SDLK_RIGHT,true);pump(window);focus(false);pump(window);focus(true);pump(window);
        require(!window.controls().buttons,"A key stayed pressed after the window lost focus");
        require(!window.closing(),"The window closed by itself");
        SDL_Event quit{};quit.type=SDL_EVENT_QUIT;require(SDL_PushEvent(&quit),"Cannot queue a close request");
        pump(window);
        require(window.closing(),"The close request was ignored");
        std::cout<<"SDL window: "<<SDL_GetCurrentVideoDriver()<<'\n';
    }
    std::filesystem::remove_all(directory);
    return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
