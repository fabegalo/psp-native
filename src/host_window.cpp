#include "host_window.hpp"
#include "host_keyboard.hpp"
#include "host_automation.hpp"
#include "psprecomp/common.hpp"
#define NOMINMAX
#include <windows.h>
#include <xinput.h>
#include <algorithm>
#include <array>
#include <vector>
#include <cstdlib>
#include <charconv>
#include <string_view>

namespace pspnative {
bool XInputHome::sample(unsigned buttons,ControllerState& state) {
    if(!(buttons&XINPUT_GAMEPAD_RIGHT_THUMB)){phase_=Phase::ready;return false;}
    if(phase_==Phase::wait_release)return false;
    state.special|=0x10000;
    const bool pressed=phase_==Phase::ready;
    phase_=Phase::held;
    return pressed;
}
Area letterbox(int width,int height) {
    const int draw_width=std::max(0,std::min(width,height*480/272)),draw_height=draw_width*272/480;
    const int left=(width-draw_width)/2,top=(height-draw_height)/2;
    return {left,top,left+draw_width,top+draw_height};
}
std::array<Area,4> letterbox_bars(int width,int height) {
    const auto image=letterbox(width,height);
    return {Area{0,0,width,image.top},Area{0,image.bottom,width,height},
            Area{0,image.top,image.left,image.bottom},Area{image.right,image.top,width,image.bottom}};
}
struct HostWindow::State {
    HWND window{};HostKeyboard keyboard;XInputHome pad_home;KeyMap keymap;unsigned scale{2};bool home{},close{},raster_toggle{};
    std::optional<HostAutomation> automation;
    std::optional<ControllerState> automated_input;
    HostAutomation::Clock::time_point next_message_poll{};
    std::vector<std::uint32_t> pixels=std::vector<std::uint32_t>(480*272);
    HMODULE xinput{};using GetState=DWORD(WINAPI*)(DWORD,XINPUT_STATE*);GetState get_state{};
    static LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM key,LPARAM data) {
        auto* self=reinterpret_cast<State*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE){self=static_cast<State*>(reinterpret_cast<CREATESTRUCTW*>(data)->lpCreateParams);self->window=window;SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}
        if(!self)return DefWindowProcW(window,message,key,data);
        switch(message) {
        case WM_KEYDOWN:case WM_SYSKEYDOWN:self->keyboard.key(unsigned(key),true);if(key==self->keymap.keys[KeyMap::Home]&&!(data&(1LL<<30)))self->home=true;if(key==VK_F8&&!(data&(1LL<<30)))self->raster_toggle=true;return 0;
        case WM_KEYUP:case WM_SYSKEYUP:self->keyboard.key(unsigned(key),false);return 0;
        case WM_KILLFOCUS:self->keyboard.release_all();self->pad_home.reset();return 0;
        case WM_CLOSE:self->close=true;self->home=true;return 0;
        case WM_ERASEBKGND:return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};HDC dc=BeginPaint(window,&paint);RECT area{};GetClientRect(window,&area);
            const int width=area.right,height=area.bottom;
            const auto image=letterbox(width,height);
            // Only the bars outside the image are cleared: the desktop compositor can show a
            // window between two GDI calls, and black under the image would flash on screen.
            const auto black=reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            for(const auto& bar:letterbox_bars(width,height))
                if(bar.right>bar.left&&bar.bottom>bar.top){const RECT r{bar.left,bar.top,bar.right,bar.bottom};FillRect(dc,&r,black);}
            BITMAPINFO bitmap{};bitmap.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bitmap.bmiHeader.biWidth=480;bitmap.bmiHeader.biHeight=-272;
            bitmap.bmiHeader.biPlanes=1;bitmap.bmiHeader.biBitCount=32;bitmap.bmiHeader.biCompression=BI_RGB;
            SetStretchBltMode(dc,COLORONCOLOR);
            StretchDIBits(dc,image.left,image.top,image.right-image.left,image.bottom-image.top,0,0,480,272,self->pixels.data(),&bitmap,DIB_RGB_COLORS,SRCCOPY);
            EndPaint(window,&paint);return 0;
        }
        }
        return DefWindowProcW(window,message,key,data);
    }
};
HostWindow::HostWindow():state_(std::make_unique<State>()) {
    if(const auto* file=std::getenv("PSP_NATIVE_INPUT_FILE");file&&*file)state_->automation.emplace(std::filesystem::path(file));
    try{if(const auto* text=std::getenv("PSP_NATIVE_KEYMAP"))state_->keymap=KeyMap::parse(text);}
    catch(const std::invalid_argument& error){throw psprecomp::Error(error.what());}
    if(const auto* text=std::getenv("PSP_NATIVE_WINDOW_SCALE")){
        const std::string_view value{text};const auto parsed=std::from_chars(value.data(),value.data()+value.size(),state_->scale);
        if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||state_->scale<1||state_->scale>4)throw psprecomp::Error("PSP_NATIVE_WINDOW_SCALE must be from 1 to 4");
    }
    state_->xinput=LoadLibraryExW(L"xinput1_4.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(state_->xinput)state_->get_state=reinterpret_cast<State::GetState>(GetProcAddress(state_->xinput,"XInputGetState"));
}
HostWindow::~HostWindow(){if(state_->window)DestroyWindow(state_->window);if(state_->xinput)FreeLibrary(state_->xinput);}
void HostWindow::show() {
    if(state_->window)return;
    const auto instance=GetModuleHandleW(nullptr);WNDCLASSW type{};type.lpfnWndProc=&State::procedure;type.hInstance=instance;type.hCursor=LoadCursor(nullptr,IDC_ARROW);type.lpszClassName=L"PspNativeFramebuffer";
    if(!RegisterClassW(&type)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)throw psprecomp::Error("Cannot register framebuffer window");
    RECT size{0,0,LONG(480*state_->scale),LONG(272*state_->scale)};AdjustWindowRect(&size,WS_OVERLAPPEDWINDOW,FALSE);
    const auto window=CreateWindowExW(0,type.lpszClassName,L"psp-native | PSP-1000 native session",WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,size.right-size.left,size.bottom-size.top,nullptr,nullptr,instance,state_.get());
    if(!window)throw psprecomp::Error("Cannot create framebuffer window");ShowWindow(window,SW_SHOW);UpdateWindow(window);
}
void HostWindow::pump(){
    const auto now=HostAutomation::Clock::now();
    // Kernel observations outnumber host input samples; avoid an empty Windows syscall each time.
    if(now>=state_->next_message_poll){
        state_->next_message_poll=now+std::chrono::milliseconds(1);
        MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}
    }
    if(state_->automation){
        // An automated HOME press is latched like the keyboard's HOME key.
        const bool held=state_->automated_input&&(state_->automated_input->special&0x10000);
        state_->automated_input=state_->automation->update(now);
        if(!held&&state_->automated_input&&(state_->automated_input->special&0x10000))state_->home=true;
    }
}
void HostWindow::present(std::span<const std::uint32_t> pixels) {
    if(pixels.size()!=480*272)throw psprecomp::Error("Invalid host framebuffer size");
    std::copy(pixels.begin(),pixels.end(),state_->pixels.begin());show();InvalidateRect(state_->window,nullptr,FALSE);UpdateWindow(state_->window);
}
void HostWindow::capture(const std::filesystem::path& directory) const {
    std::filesystem::create_directories(directory);
    unsigned count=0;for(const auto& entry:std::filesystem::directory_iterator(directory))if(entry.is_regular_file()&&++count>=200)throw psprecomp::Error("Frame capture diagnostic limit reached");
    const auto path=directory/(std::to_wstring(GetTickCount64())+L"-frame.bmp");
    const auto file=CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)throw psprecomp::Error("Cannot create a new private frame capture");
    BITMAPFILEHEADER header{};header.bfType=0x4d42;header.bfOffBits=sizeof(header)+sizeof(BITMAPINFOHEADER);header.bfSize=header.bfOffBits+480*272*4;
    BITMAPINFOHEADER info{};info.biSize=sizeof(info);info.biWidth=480;info.biHeight=-272;info.biPlanes=1;info.biBitCount=32;info.biCompression=BI_RGB;info.biSizeImage=480*272*4;
    DWORD written{};bool ok=WriteFile(file,&header,sizeof(header),&written,nullptr)&&written==sizeof(header);
    ok=ok&&WriteFile(file,&info,sizeof(info),&written,nullptr)&&written==sizeof(info);
    ok=ok&&WriteFile(file,state_->pixels.data(),info.biSizeImage,&written,nullptr)&&written==info.biSizeImage;
    CloseHandle(file);if(!ok)throw psprecomp::Error("Cannot finish private frame capture");
}
bool HostWindow::take_home(){const bool value=state_->home;state_->home=false;return value;}
bool HostWindow::take_raster_toggle(){const bool value=state_->raster_toggle;state_->raster_toggle=false;return value;}
bool HostWindow::closing() const{return state_->close;}
ControllerState HostWindow::controls() const {
    if(state_->automated_input)return *state_->automated_input;
    ControllerState result;
    if(!state_->window||GetForegroundWindow()!=state_->window)return result;
    // A down/up pair may queue during a slow GE draw; preserve the tap for one input sample.
    const auto keys=state_->keyboard.sample();
    const auto& map=state_->keymap.keys;
    for(unsigned i=0;i<KeyMap::buttons.size();++i)if(keys[map[i]])result.buttons|=KeyMap::buttons[i];
    if(keys[map[KeyMap::Home]])result.special|=0x10000;
    if(state_->get_state){XINPUT_STATE pad{};if(state_->get_state(0,&pad)==ERROR_SUCCESS){
        if(state_->pad_home.sample(pad.Gamepad.wButtons,result))state_->home=true;
        constexpr std::pair<unsigned,unsigned> buttons[]={{XINPUT_GAMEPAD_BACK,1},{XINPUT_GAMEPAD_START,8},{XINPUT_GAMEPAD_DPAD_UP,16},{XINPUT_GAMEPAD_DPAD_RIGHT,32},{XINPUT_GAMEPAD_DPAD_DOWN,64},{XINPUT_GAMEPAD_DPAD_LEFT,128},{XINPUT_GAMEPAD_LEFT_SHOULDER,256},{XINPUT_GAMEPAD_RIGHT_SHOULDER,512},{XINPUT_GAMEPAD_Y,0x1000},{XINPUT_GAMEPAD_B,0x2000},{XINPUT_GAMEPAD_A,0x4000},{XINPUT_GAMEPAD_X,0x8000}};
        for(auto [key,button]:buttons)if(pad.Gamepad.wButtons&key)result.buttons|=button;
        result.x=static_cast<std::uint8_t>((int(pad.Gamepad.sThumbLX)+32768)>>8);result.y=static_cast<std::uint8_t>(std::clamp(32768-int(pad.Gamepad.sThumbLY),0,65535)>>8);
    }else state_->pad_home.reset();}
    if(keys[map[KeyMap::AnalogLeft]]||keys[map[KeyMap::AnalogRight]])result.x=keys[map[KeyMap::AnalogLeft]]?0:255;
    if(keys[map[KeyMap::AnalogUp]]||keys[map[KeyMap::AnalogDown]])result.y=keys[map[KeyMap::AnalogUp]]?0:255;
    return result;
}
}
