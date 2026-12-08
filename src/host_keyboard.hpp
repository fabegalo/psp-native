#pragma once
#include <array>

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
}
