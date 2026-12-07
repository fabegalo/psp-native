#include "fixture_elf.hpp"
#include "psp_media.hpp"
#include "psp_mpeg.hpp"
#include "psp_sas.hpp"
#include <initializer_list>
#include <iostream>
#include <stdexcept>

void require(bool value) {if(!value)throw std::runtime_error("PSP media service regression");}
void entry(psprecomp::Runtime&,psprecomp::AllegrexContext&) {}
int main() {
    try {
        psprecomp::Runtime runtime;auto image=psprecomp::Elf32Image::from_bytes(fixture_elf());image.load_into(runtime.memory());
        runtime.register_function(0x08804000,&entry,"entry");
        pspnative::Kernel kernel(runtime,image,0x08804000);kernel.boot(0x08804000,"test");
        pspnative::UtilityModules modules(kernel);pspnative::MediaServices media(kernel,modules);pspnative::SasServices sas(kernel,modules);pspnative::MpegServices mpeg(kernel,modules);
        auto& memory=runtime.memory();
        auto call=[&](const char* library,unsigned nid,std::initializer_list<unsigned> args) {
            runtime.cpu().pc=0x08804010;runtime.cpu().gpr[31]=0x08804018;unsigned i=4;for(auto value:args)runtime.cpu().gpr[i++]=value;
            runtime.invoke_import(library,nid,runtime.cpu());require(!runtime.stopped());return runtime.cpu().gpr[2];
        };
        auto load=[&](unsigned id){return call("sceUtility",0x2A2B3DE0,{id});};
        require(load(0x300)==0);require(load(0x300)==0x80111102);
        require(load(0x301)==0);require(load(0x302)==0);require(load(0x303)==0);
        require(call("sceMpeg",0x682A619B,{})==0);
        require(call("sceMpeg",0xD7A29F46,{4})==4*2152);
        require(call("sceMpeg",0x37295ED8,{0x08910000,4,0x08920000,4*2152,0x08804000,123})==0);
        require(memory.load32(0x08910000+20)==0x08920000&&memory.load32(0x08910000+28)==123);
        require(call("sceMpeg",0xB5F6DC87,{0x08910000})==4);
        require(call("sceMpeg",0xD8C5F121,{0x08910100,0x08930000,65536,0x08910000,512,0,0})==0);
        require(memory.load32(0x08910100)==0x08930000);
        require(call("sceMpeg",0x606A4649,{0x08910100})==0);
        require(call("sceMpeg",0x13407F13,{0x08910000})==0);
        constexpr unsigned core=0x08900000,source=0x08901000,output=0x08902000;
        auto sas_call=[&](unsigned nid,std::initializer_list<unsigned> args){return call("sceSasCore",nid,args);};
        require(sas_call(0x42778A9F,{core,64,32,0,44100})==0);
        require(sas_call(0x42778A9F,{core,64,32,0,44100})==0x80420101);
        for(unsigned i=0;i<64;++i)memory.store16(source+2*i,static_cast<std::uint16_t>(int(i)*256-8192));
        require(sas_call(0xE1CD9561,{core,0,source,64,UINT32_MAX})==0);
        require(sas_call(0x019B25EB,{core,0,1,0x40000000,0,0,0})==0);
        require(sas_call(0x9EC3676A,{core,0,1,5,0,0,0})==0);
        require(sas_call(0x76F01ACA,{core,0})==0);
        require(sas_call(0x787D04D5,{core,1,1})==0);require(sas_call(0xA3589D81,{core,output})==0);
        for(unsigned i=0;i<64;++i)require(memory.load32(output+4*i)==0);
        require(sas_call(0x787D04D5,{core,1,0})==0);require(sas_call(0xA3589D81,{core,output})==0);
        for(unsigned i=0;i<64;++i){const auto expected=static_cast<std::uint16_t>(int(i)*256-8192);require(memory.load16(output+4*i)==expected&&memory.load16(output+4*i+2)==expected);}
        memory.store8(source,12);memory.store8(source+1,1);for(unsigned i=2;i<16;++i)memory.store8(source+i,0x11);
        require(sas_call(0x99944089,{core,0,source,16,0})==0);require(sas_call(0x76F01ACA,{core,0})==0);
        require(sas_call(0xA3589D81,{core,output})==0);
        for(unsigned i=0;i<64;++i)require(memory.load16(output+4*i)==(i<28?1:0));
        require(sas_call(0x68A46B95,{core})==1);
        require(sas_call(0xAD84D37F,{core,0,0})==0x80420012);
        require(sas_call(0xAD84D37F,{core,32,4096})==0x80420010);
        std::cout<<"HLE module lifecycle, MPEG buffers, SAS PCM/VAG, pause and validation passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
