#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>

namespace pspnative {
class HostKeyboard {
public:
    void key(unsigned code,bool down){if(code<held_.size()){held_[code]=down;if(down)pressed_[code]=true;}}
    void release_all(){held_.fill(false);pressed_.fill(false);}
    std::array<bool,256> sample(){
        auto result=held_;for(unsigned i=0;i<result.size();++i)result[i]=result[i]||pressed_[i];
        pressed_.fill(false);return result;
    }
private:
    std::array<bool,256> held_{},pressed_{};
};

// Host keys (Windows virtual-key codes) for each PSP button, the analog stick directions and HOME.
// PSP_NATIVE_KEYMAP overrides them as "Name=VK[,Name=VK...]"; the launcher writes it.
struct KeyMap {
    enum Input:unsigned {Select,Start,Up,Right,Down,Left,L,R,Triangle,Circle,Cross,Square,AnalogUp,AnalogDown,AnalogLeft,AnalogRight,Home,Count};
    static constexpr std::array<std::string_view,Count> names{"Select","Start","Up","Right","Down","Left","L","R","Triangle","Circle","Cross","Square","AnalogUp","AnalogDown","AnalogLeft","AnalogRight","Home"};
    static constexpr std::array<unsigned,Square+1> buttons{0x1,0x8,0x10,0x20,0x40,0x80,0x100,0x200,0x1000,0x2000,0x4000,0x8000};
    std::array<unsigned,Count> keys{0x10,0x0D,0x26,0x27,0x28,0x25,'Q','W','S','X','Z','A','I','K','J','L',0x1B};
    // F9 slides the screen of a console that has one, unless the player gave the key to a button.
    static constexpr unsigned slider=0x78,slider_bit=0x20000000;
    bool slides(const std::array<bool,256>& held) const {return held[slider]&&std::find(keys.begin(),keys.end(),slider)==keys.end();}
    static KeyMap parse(std::string_view text) {
        KeyMap map;std::array<bool,Count> seen{};
        if(!text.empty()&&text.back()==',')throw std::invalid_argument("PSP_NATIVE_KEYMAP ends with a comma");
        while(!text.empty()) {
            const auto comma=text.find(',');const auto item=text.substr(0,comma);text=comma==text.npos?std::string_view{}:text.substr(comma+1);
            const auto equals=item.find('=');unsigned index=0,key=0;
            while(index<Count&&names[index]!=item.substr(0,equals))++index;
            const auto value=equals==item.npos?std::string_view{}:item.substr(equals+1);
            const auto parsed=std::from_chars(value.data(),value.data()+value.size(),key);
            if(index==Count||seen[index]||value.empty()||parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||key<1||key>254||key==0x77)
                throw std::invalid_argument("PSP_NATIVE_KEYMAP must list Name=VK pairs (VK 1-254, not F8) with known, unrepeated names: "+std::string(item));
            seen[index]=true;map.keys[index]=key;
        }
        for(unsigned i=0;i<Count;++i)for(unsigned j=i+1;j<Count;++j)
            if(map.keys[i]==map.keys[j])throw std::invalid_argument("PSP_NATIVE_KEYMAP binds one key twice: "+std::string(names[i])+", "+std::string(names[j]));
        return map;
    }
};
}
