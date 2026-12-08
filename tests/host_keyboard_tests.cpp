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
    std::cout<<"Queued taps, held keys, simultaneous input and focus loss passed\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
