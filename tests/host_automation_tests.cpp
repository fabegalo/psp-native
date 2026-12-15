#include "host_automation.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>

void require(bool value){if(!value)throw std::runtime_error("Host automation regression");}
int main(){
    const auto path=std::filesystem::current_path()/("host-input-test-"+std::to_string(pspnative::HostAutomation::Clock::now().time_since_epoch().count())+".txt");
    try{
        using namespace std::chrono;using Automation=pspnative::HostAutomation;
        Automation automation(path);auto now=Automation::Clock::time_point{}+seconds(100);
        auto send=[&](const std::string& text){std::ofstream file(path,std::ios::binary|std::ios::trunc);file<<text;file.close();now+=milliseconds(60);return automation.update(now);};
        require(!automation.update(now));
        const auto start=send("1 8 128 128 700\n");require(start&&start->buttons==8&&automation.sequence()==1);
        require(automation.update(now+milliseconds(699))->buttons==8);
        now+=milliseconds(701);require(!automation.update(now));
        require(!send("1 16384 128 128 700")&&automation.sequence()==1);
        const auto cross=send("2 16384 0 255 1000");require(cross&&cross->buttons==16384&&cross->x==0&&cross->y==255);
        for(const auto& invalid:{"3 4 128 128 500","3 8 256 128 500","3 8 128 128 10001","-1 8 128 128 500","3 8 128 128 0","3 8 128 128 5 extra","3 8 128","18446744073709551616 8 128 128 5"}){
            send(invalid);require(automation.sequence()==2);
        }
        send(std::string(257,'1'));require(automation.sequence()==2);
        require(!send("3 0 128 128 0")&&automation.sequence()==3);
        const auto neutral=send("4 0 128 128 500");require(neutral&&!neutral->buttons&&neutral->x==128&&neutral->y==128);
        // HOME is the system button: it reaches the special word, never the pad buttons.
        const auto home=send("5 65536 128 128 200");require(home&&!home->buttons&&home->special==0x10000);
        std::filesystem::remove(path);now+=seconds(1);require(!automation.update(now));
        std::cout<<"Timed START/cross/axes, replay rejection, neutral release, malformed/oversized commands and timeout passed\n";return 0;
    }catch(const std::exception& error){std::filesystem::remove(path);std::cerr<<error.what()<<'\n';return 1;}
}
