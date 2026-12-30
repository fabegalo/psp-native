#include "host_automation.hpp"
#include <array>
#include <charconv>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace pspnative {
void HostAutomation::reject(const char* reason){
    if(last_error_!=reason){last_error_=reason;std::cerr<<"Host automation rejected: "<<reason<<'\n';}
}
std::optional<ControllerState> HostAutomation::update(Clock::time_point now){
    if(now>=next_read_){
        next_read_=now+std::chrono::milliseconds(50);
        std::error_code error;
        const bool regular=std::filesystem::is_regular_file(file_,error);
        if(regular){
            std::ifstream input(file_,std::ios::binary);
            if(input){
                std::array<char,257> bytes{};input.read(bytes.data(),bytes.size());
                const std::string text(bytes.data(),static_cast<std::size_t>(input.gcount()));
                if(!input.bad()&&text!=last_text_){
                    last_text_=text;
                    try{
                        if(text.size()>256)throw std::runtime_error("command exceeds 256 bytes");
                        std::istringstream fields(text);std::array<std::uint64_t,5> values{};std::string token;
                        for(auto& value:values){
                            if(!(fields>>token))throw std::runtime_error("expected sequence buttons x y duration_ms");
                            const auto parsed=std::from_chars(token.data(),token.data()+token.size(),value);
                            if(parsed.ec!=std::errc{}||parsed.ptr!=token.data()+token.size())throw std::runtime_error("expected unsigned decimal values");
                        }
                        if(fields>>token)throw std::runtime_error("unexpected command fields");
                        const auto [sequence,buttons,x,y,duration]=values;
                        // HOME (0x10000) and the slider switch (0x20000000) go to the special word, not the pad buttons.
                        if(!sequence||(buttons&~std::uint64_t{0x2001f3f9})||x>255||y>255||duration>10000)
                            throw std::runtime_error("invalid sequence, PSP buttons, axes or duration");
                        if(!duration&&(buttons||x!=128||y!=128))throw std::runtime_error("zero duration requires neutral input");
                        if(sequence>sequence_){
                            sequence_=sequence;state_={static_cast<unsigned>(buttons&0xffff),static_cast<std::uint8_t>(x),static_cast<std::uint8_t>(y),static_cast<unsigned>(buttons&0x20010000)};
                            release_=now+std::chrono::milliseconds(duration);last_error_.clear();
                            std::cout<<"Host automation accepted: id="<<sequence<<" buttons="<<buttons<<" x="<<x<<" y="<<y<<" duration_ms="<<duration<<'\n';
                        }
                    }catch(const std::exception& failure){reject(failure.what());}
                }
            }else reject("cannot open command file");
        }else if(error&&error!=std::errc::no_such_file_or_directory){
            reject("cannot inspect command file");
        }else if(!error&&std::filesystem::exists(file_,error)){
            reject("command path must be a regular file");
        }
    }
    return now<release_?std::optional<ControllerState>{state_}:std::nullopt;
}
}
