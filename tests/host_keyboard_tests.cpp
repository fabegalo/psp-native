#include "host_keyboard.hpp"
#include <iostream>
#include <stdexcept>
void require(bool value){if(!value)throw std::runtime_error("Host keyboard sampling regression");}
int main(){try{
    pspnative::HostKeyboard keyboard;
    require(!keyboard.sample()[13]);
    keyboard.key(13,true);keyboard.key(13,false);require(keyboard.sample()[13]);require(!keyboard.sample()[13]);
    keyboard.key('Z',true);require(keyboard.sample()['Z']);require(keyboard.sample()['Z']);
    keyboard.key('Z',false);require(!keyboard.sample()['Z']);
    keyboard.key(13,true);keyboard.key('Z',true);keyboard.key('Z',false);
    const auto chord=keyboard.sample();require(chord[13]&&chord['Z']);require(!keyboard.sample()['Z']);
    keyboard.release_all();require(!keyboard.sample()[13]);
    keyboard.key('Z',true);keyboard.key('Z',false);keyboard.release_all();require(!keyboard.sample()['Z']);
    keyboard.key(256,true);keyboard.key(0xffffffffu,false);
    const auto defaults=pspnative::KeyMap::parse("");require(defaults.keys[pspnative::KeyMap::Cross]=='Z'&&defaults.keys[pspnative::KeyMap::Home]==0x1B);
    const auto custom=pspnative::KeyMap::parse("Cross=75,AnalogDown=90,Home=8");
    require(custom.keys[pspnative::KeyMap::Cross]==75&&custom.keys[pspnative::KeyMap::AnalogDown]==90&&custom.keys[pspnative::KeyMap::Home]==8&&custom.keys[pspnative::KeyMap::Start]==0x0D);
    std::array<bool,256> held{};require(!defaults.slides(held));
    held[pspnative::KeyMap::slider]=true;require(defaults.slides(held)&&!pspnative::KeyMap::parse("Start=120").slides(held));
    for(const char* invalid:{"Cross","Cross=","Cross=0","Cross=255","Cross=119","Cross=9x","Turbo=65","Cross=65,Cross=66","Cross=81",",","Cross=65,"}){
        bool rejected=false;try{pspnative::KeyMap::parse(invalid);}catch(const std::invalid_argument&){rejected=true;}require(rejected);
    }
    std::cout<<"Queued taps, held keys, simultaneous input, focus loss and key maps passed\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
