// The triangle loop for the state most 3D draws share, four pixels at a time with fragment()'s exact results.
// psp_ge_fragment.cpp includes this once per instruction set, each time with its own PSP_NATIVE_SPANS_NAME,
// PSP_NATIVE_SPANS_SPACE and PSP_NATIVE_SPANS_AVX2; the sets differ only in how four doubles are held.
namespace PSP_NATIVE_SPANS_SPACE {
// Four neighbouring pixels: 32-bit values in one register, 16-bit channels in two (RGBARGBA) and doubles in one or two.
struct Channels {__m128i low,high;};
#if PSP_NATIVE_SPANS_AVX2
struct Doubles {__m256d all;};
struct Corners {
    __m256d a,b,c;
    Corners(double x,double y,double z):a(_mm256_set1_pd(x)),b(_mm256_set1_pd(y)),c(_mm256_set1_pd(z)){}
};
PSP_NATIVE_FORCEINLINE Doubles weigh(const Doubles& w0,const Doubles& w1,const Doubles& w2,const Corners& v){
    return {_mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(w0.all,v.a),_mm256_mul_pd(w1.all,v.b)),_mm256_mul_pd(w2.all,v.c))};
}
PSP_NATIVE_FORCEINLINE __m128 narrow(const Doubles& v){return _mm256_cvtpd_ps(v.all);}
PSP_NATIVE_FORCEINLINE Doubles divide(const Doubles& v,const Doubles& by){return {_mm256_div_pd(v.all,by.all)};}
PSP_NATIVE_FORCEINLINE Doubles add(const Doubles& v,const Doubles& by){return {_mm256_add_pd(v.all,by.all)};}
PSP_NATIVE_FORCEINLINE Doubles repeat(double v){return {_mm256_set1_pd(v)};}
PSP_NATIVE_FORCEINLINE Doubles steps(double v){return {_mm256_setr_pd(0,v,2*v,3*v)};}
PSP_NATIVE_FORCEINLINE unsigned at_least(const Doubles& v,const Doubles& limit){return unsigned(_mm256_movemask_pd(_mm256_cmp_pd(v.all,limit.all,_CMP_GE_OQ)));}
PSP_NATIVE_FORCEINLINE __m128 not_positive(const Doubles& v){
    const auto mask=_mm256_cmp_pd(v.all,_mm256_setzero_pd(),_CMP_LE_OQ);
    return _mm_shuffle_ps(_mm_castpd_ps(_mm256_castpd256_pd128(mask)),_mm_castpd_ps(_mm256_extractf128_pd(mask,1)),0x88);
}
PSP_NATIVE_FORCEINLINE __m128i whole_byte(const Doubles& v){return _mm256_cvttpd_epi32(_mm256_min_pd(_mm256_max_pd(v.all,_mm256_setzero_pd()),_mm256_set1_pd(255.0)));}
#else
struct Doubles {__m128d low,high;};
struct Corners {
    __m128d a,b,c;
    Corners(double x,double y,double z):a(_mm_set1_pd(x)),b(_mm_set1_pd(y)),c(_mm_set1_pd(z)){}
};
PSP_NATIVE_FORCEINLINE Doubles weigh(const Doubles& w0,const Doubles& w1,const Doubles& w2,const Corners& v){
    return {_mm_add_pd(_mm_add_pd(_mm_mul_pd(w0.low,v.a),_mm_mul_pd(w1.low,v.b)),_mm_mul_pd(w2.low,v.c)),
        _mm_add_pd(_mm_add_pd(_mm_mul_pd(w0.high,v.a),_mm_mul_pd(w1.high,v.b)),_mm_mul_pd(w2.high,v.c))};
}
PSP_NATIVE_FORCEINLINE __m128 narrow(const Doubles& v){return _mm_movelh_ps(_mm_cvtpd_ps(v.low),_mm_cvtpd_ps(v.high));}
PSP_NATIVE_FORCEINLINE Doubles divide(const Doubles& v,const Doubles& by){return {_mm_div_pd(v.low,by.low),_mm_div_pd(v.high,by.high)};}
PSP_NATIVE_FORCEINLINE Doubles add(const Doubles& v,const Doubles& by){return {_mm_add_pd(v.low,by.low),_mm_add_pd(v.high,by.high)};}
PSP_NATIVE_FORCEINLINE Doubles repeat(double v){return {_mm_set1_pd(v),_mm_set1_pd(v)};}
PSP_NATIVE_FORCEINLINE Doubles steps(double v){return {_mm_setr_pd(0,v),_mm_setr_pd(2*v,3*v)};}
PSP_NATIVE_FORCEINLINE unsigned at_least(const Doubles& v,const Doubles& limit){return unsigned(_mm_movemask_pd(_mm_cmpge_pd(v.low,limit.low))|_mm_movemask_pd(_mm_cmpge_pd(v.high,limit.high))<<2);}
PSP_NATIVE_FORCEINLINE __m128 not_positive(const Doubles& v){const auto zero=_mm_setzero_pd();return _mm_shuffle_ps(_mm_castpd_ps(_mm_cmple_pd(v.low,zero)),_mm_castpd_ps(_mm_cmple_pd(v.high,zero)),0x88);}
PSP_NATIVE_FORCEINLINE __m128i whole_byte(const Doubles& v){
    const auto whole=[](__m128d half){return _mm_cvttpd_epi32(_mm_min_pd(_mm_max_pd(half,_mm_setzero_pd()),_mm_set1_pd(255.0)));};
    return _mm_unpacklo_epi64(whole(v.low),whole(v.high));
}
#endif
// An attribute clamped to a color byte and truncated.
PSP_NATIVE_FORCEINLINE __m128i byte_value(const Doubles& v){return _mm_cvttps_epi32(_mm_min_ps(_mm_max_ps(narrow(v),_mm_setzero_ps()),_mm_set1_ps(255.0f)));}
PSP_NATIVE_FORCEINLINE __m128i select(__m128i mask,__m128i yes,__m128i no){return _mm_or_si128(_mm_and_si128(mask,yes),_mm_andnot_si128(mask,no));}
PSP_NATIVE_FORCEINLINE unsigned lane_bits(__m128i mask){return unsigned(_mm_movemask_ps(_mm_castsi128_ps(mask)));}
PSP_NATIVE_FORCEINLINE __m128i lane_mask(unsigned bits){return _mm_cmpgt_epi32(_mm_and_si128(_mm_set1_epi32(int(bits)),_mm_setr_epi32(1,2,4,8)),_mm_setzero_si128());}
// compare() for one function; operands stay below 2^31.
struct Comparison {
    __m128i less,equal,greater;
    explicit Comparison(unsigned function){
        const auto passes=[&](unsigned a,unsigned b){return _mm_set1_epi32(compare(function,a,b)?-1:0);};less=passes(0,1);equal=passes(1,1);greater=passes(1,0);
    }
    PSP_NATIVE_FORCEINLINE __m128i operator()(__m128i a,__m128i b)const{
        const auto below=_mm_cmplt_epi32(a,b),same=_mm_cmpeq_epi32(a,b);
        return _mm_or_si128(_mm_or_si128(_mm_and_si128(below,less),_mm_and_si128(same,equal)),_mm_andnot_si128(_mm_or_si128(below,same),greater));
    }
};
PSP_NATIVE_FORCEINLINE Channels channels(__m128i colors){const auto zero=_mm_setzero_si128();return {_mm_unpacklo_epi8(colors,zero),_mm_unpackhi_epi8(colors,zero)};}
PSP_NATIVE_FORCEINLINE __m128i repeated(unsigned color){return channels(_mm_set1_epi32(int(color))).low;}
PSP_NATIVE_FORCEINLINE Channels interleave(__m128i red,__m128i green,__m128i blue,__m128i alpha){
    const auto rg=_mm_or_si128(red,_mm_slli_epi32(green,16)),ba=_mm_or_si128(blue,_mm_slli_epi32(alpha,16));
    return {_mm_unpacklo_epi32(rg,ba),_mm_unpackhi_epi32(rg,ba)};
}
// Applies one 16-bit operation to both halves.
template<class Operation,class...Values>PSP_NATIVE_FORCEINLINE Channels each(Operation&& operation,const Values&...values){return {operation(values.low...),operation(values.high...)};}
PSP_NATIVE_FORCEINLINE __m128i alphas(__m128i colors){return _mm_shufflehi_epi16(_mm_shufflelo_epi16(colors,0xff),0xff);}
PSP_NATIVE_FORCEINLINE __m128i with_alpha(__m128i rgb,__m128i alpha){
    const auto lane=_mm_setr_epi16(0,0,0,-1,0,0,0,-1);return _mm_or_si128(_mm_andnot_si128(lane,rgb),_mm_and_si128(lane,alpha));
}
// ((2c+1)*(2f+1))>>10 per channel: both operands scaled by 8 stay below 2^16 and leave the quotient in the high half.
PSP_NATIVE_FORCEINLINE __m128i blend_term(__m128i color,__m128i factor){
    const auto scaled=[](__m128i v){return _mm_slli_epi16(_mm_add_epi16(_mm_add_epi16(v,v),_mm_set1_epi16(1)),3);};
    return _mm_mulhi_epu16(scaled(color),scaled(factor));
}
PSP_NATIVE_FORCEINLINE __m128i floor_ps(__m128 value){
    const auto truncated=_mm_cvttps_epi32(value);
    return _mm_add_epi32(truncated,_mm_castps_si128(_mm_cmpgt_ps(_mm_cvtepi32_ps(truncated),value)));
}
// floor(16p) of a texel coordinate less half a texel, with bilinear_split's subtraction for the fraction below zero.
struct Split {__m128i texel,fraction;};
PSP_NATIVE_FORCEINLINE Split split(__m128 coordinate){
    const auto sixteen=_mm_set1_ps(16.0f);const auto point=_mm_sub_ps(coordinate,_mm_set1_ps(0.5f));
    const auto scaled=floor_ps(_mm_mul_ps(point,sixteen)),texel=_mm_srai_epi32(scaled,4);
    auto fraction=_mm_and_si128(scaled,_mm_set1_epi32(15));
    if(const auto below=_mm_cmplt_ps(point,_mm_setzero_ps());_mm_movemask_ps(below)){
        // Small results of the subtraction clamp alike as 16-bit halves.
        auto rounded=floor_ps(_mm_mul_ps(_mm_sub_ps(point,_mm_cvtepi32_ps(texel)),sixteen));
        rounded=_mm_min_epi16(_mm_max_epi16(rounded,_mm_setzero_si128()),_mm_set1_epi32(15));
        fraction=select(_mm_castps_si128(below),rounded,fraction);
    }
    return {texel,fraction};
}
PSP_NATIVE_FORCEINLINE __m128i wrap(__m128i texel,__m128i mask,bool clamp){
    if(!clamp)return _mm_and_si128(texel,mask);
    const auto positive=_mm_andnot_si128(_mm_srai_epi32(texel,31),texel);
    return select(_mm_cmpgt_epi32(positive,mask),mask,positive);
}
}
template<unsigned Texels,unsigned Blend>
bool GeServices::PSP_NATIVE_SPANS_NAME(const SpanState& state,const RasterTriangle& item,int first,int last,RasterCounters& total){
    using namespace PSP_NATIVE_SPANS_SPACE;
    const FragmentState& s=state.fragments;const TextureState& t=state.textures;
    const auto& a=item.a;const auto& b=item.b;const auto& c=item.c;
    const auto plain=[](float value){return std::abs(value)<1e30f;};  // also false for NaN
    for(const auto* p:{&a,&b,&c})if(!plain(p->z)||(state.fogged&&!plain(p->fog))||(state.secondary&&!(plain(p->secondary[0])&&plain(p->secondary[1])&&plain(p->secondary[2]))))return false;
    const Corners z_corners(a.z,b.z,c.z),q_corners(a.q,b.q,c.q),u_corners(a.u,b.u,c.u),v_corners(a.v,b.v,c.v),fog_corners(a.fog,b.fog,c.fog);
    const Corners color_corners[]{{a.color[0],b.color[0],c.color[0]},{a.color[1],b.color[1],c.color[1]},{a.color[2],b.color[2],c.color[2]},{a.color[3],b.color[3],c.color[3]}};
    const Corners secondary_corners[]{{a.secondary[0],b.secondary[0],c.secondary[0]},{a.secondary[1],b.secondary[1],c.secondary[1]},{a.secondary[2],b.secondary[2],c.secondary[2]}};
    // Edge values are integers far below 2^53 (coordinates stay within 2^20 subpixels), so doubles step them exactly.
    struct Edge {Doubles next,four,threshold;double row,row_step,step;};
    const int x0=item.bounds[0],x1=item.bounds[2];
    const auto edge=[&](const Screen& p,const Screen& q){
        const double step=double((q.y-p.y)*-16);
        return Edge{steps(step),repeat(4*step),repeat(q.y<p.y||(q.y==p.y&&q.x>p.x)?0.0:1.0),
            double((q.x-p.x)*(std::int64_t(first)*16+8-p.y)-(q.y-p.y)*(std::int64_t(x0)*16+8-p.x)),double((q.x-p.x)*16),step};
    };
    Edge edges[]{edge(b,c),edge(c,a),edge(a,b)};
    const auto area=repeat(double(item.area));
    const auto zero=_mm_setzero_si128(),full=_mm_set1_epi16(255),rgb_bits=_mm_set1_epi32(0xffffff);
    const auto flat=repeated(state.flat),fog_color=repeated(s.fog_color),fixed_source=repeated(s.fixed_source),fixed_destination=repeated(s.fixed_destination);
    unsigned flat_add{};
    if(state.secondary&&!state.gouraud)for(unsigned channel=0;channel<3;++channel)flat_add|=std::min(255u,unsigned(std::min(std::max(item.flat_secondary[channel],0.0f),255.0f))*state.multiplier)<<(8*channel);
    const auto flat_secondary=repeated(flat_add);
    const auto near_z=_mm_set1_ps(state.near_z),far_z=_mm_set1_ps(state.far_z);
    const Comparison depth_passes(s.depth_fn),stencil_passes(s.stencil_test_register);
    const auto stencil_mask=_mm_set1_epi32(int(s.stencil_mask)),stencil_reference=_mm_set1_epi32(int(s.stencil_ref&s.stencil_mask)),write_mask=_mm_set1_epi32(int(s.write_mask));
    const auto with_stencil=[&](__m128i value,__m128i stencil,unsigned operation){
        const auto one=_mm_set1_epi32(1),byte=_mm_set1_epi32(255),kept=_mm_set1_epi32(int(s.stencil_protected));auto next=stencil;
        switch(operation&7){case 0:break;case 1:next=zero;break;case 2:next=_mm_set1_epi32(int(s.stencil_ref));break;case 3:next=_mm_xor_si128(stencil,byte);break;
        case 4:next=_mm_adds_epu8(stencil,one);break;default:next=_mm_subs_epu8(stencil,one);break;}
        return _mm_or_si128(_mm_and_si128(value,rgb_bits),_mm_slli_epi32(_mm_and_si128(select(kept,stencil,next),byte),24));
    };
    const auto mask_u=_mm_set1_epi32(int(t.width)-1),mask_v=_mm_set1_epi32(int(t.height)-1),texture_stride=_mm_set1_epi32(int(t.swizzle?t.row_bytes/16:t.row_bytes));
    const auto texel_row=[&](__m128i y){  // row and stride stay below 2^15
        if(!t.swizzle)return _mm_madd_epi16(y,texture_stride);
        return _mm_add_epi32(_mm_slli_epi32(_mm_madd_epi16(_mm_srli_epi32(y,3),texture_stride),7),_mm_slli_epi32(_mm_and_si128(y,_mm_set1_epi32(7)),4));
    };
    const auto texel_column=[&](__m128i x){
        const auto byte=Texels==rgba_texels?_mm_slli_epi32(x,2):Texels==rgb565_texels?_mm_slli_epi32(x,1):Texels==index4_texels?_mm_srli_epi32(x,1):x;
        return t.swizzle?_mm_or_si128(_mm_slli_epi32(_mm_srli_epi32(byte,4),7),_mm_and_si128(byte,_mm_set1_epi32(15))):byte;
    };
    // The texels of four pixels at (x, y); every wrapped coordinate, a rejected pixel's too, lies inside the texture.
    const auto texels=[&](__m128i column,__m128i row,__m128i x){
        alignas(16) unsigned at[4],odd[4]{};_mm_store_si128(reinterpret_cast<__m128i*>(at),_mm_add_epi32(row,column));
        if constexpr(Texels==index4_texels)_mm_store_si128(reinterpret_cast<__m128i*>(odd),_mm_slli_epi32(_mm_and_si128(x,_mm_set1_epi32(1)),2));
        const auto load=[&](unsigned lane)->int{
            const auto* p=t.direct+at[lane];
            if constexpr(Texels==index8_texels)return int(t.palette[*p]);
            else if constexpr(Texels==index4_texels)return int(t.palette[(*p>>odd[lane])&15]);
            else if constexpr(Texels==rgba_texels){int word;std::memcpy(&word,p,4);return word;}
            else return int(rgba_from_565_bytes(p[0],p[1]));
        };
        return channels(_mm_setr_epi32(load(0),load(1),load(2),load(3)));
    };
    RasterCounters counts{};
    // Pixels x..x+3 of row y whose bit is set in `inside`; e holds their edge values.
    const auto shade=[&](int x,int y,unsigned inside,const Doubles (&e)[3]){
        const auto w0=divide(e[0],area),w1=divide(e[1],area),w2=divide(e[2],area);
        const auto z=narrow(weigh(w0,w1,w2,z_corners));
        if(!state.through)inside&=~unsigned(_mm_movemask_ps(_mm_or_ps(_mm_cmplt_ps(z,near_z),_mm_cmpgt_ps(z,far_z))));
        if(!inside)return;
        counts.inputs+=unsigned(std::popcount(inside));
        const auto depth=_mm_cvttps_epi32(_mm_min_ps(_mm_max_ps(z,_mm_setzero_ps()),_mm_set1_ps(65535.0f)));
        // eDRAM translation keeps the bytes of a 32-byte block together, so each pixel's block resolves its address.
        const unsigned depth_address=s.depth_base+(unsigned(y)*s.depth_width+unsigned(x))*2;
        const auto depth_bytes=[&](unsigned lane){return s.depth?s.depth+(std::size_t(y)*s.depth_width+unsigned(x)+lane)*2:s.edram+edram_offset(depth_address+lane*2,s.translation);};
        const bool depth_joined=s.depth_test&&unsigned(x)+4<=s.depth_width&&(s.depth||(depth_address&31)<=24);
        auto* const depth_live=depth_joined?depth_bytes(0):nullptr;
        __m128i visible=_mm_set1_epi32(-1),stored_depth=zero;
        if(s.depth_test){
            if(depth_joined)stored_depth=_mm_unpacklo_epi16(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(depth_live)),zero);
            else{
                alignas(16) unsigned values[4]{};
                for(unsigned lane=0;lane<4;++lane)if(inside>>lane&1){std::uint16_t value;std::memcpy(&value,depth_bytes(lane),2);values[lane]=value;}
                stored_depth=_mm_load_si128(reinterpret_cast<const __m128i*>(values));
            }
            visible=depth_passes(depth,stored_depth);
            if(s.hides&&!(inside&=lane_bits(visible)))return;
        }
        Channels color{flat,flat};
        if(state.gouraud)color=interleave(byte_value(weigh(w0,w1,w2,color_corners[0])),byte_value(weigh(w0,w1,w2,color_corners[1])),byte_value(weigh(w0,w1,w2,color_corners[2])),byte_value(weigh(w0,w1,w2,color_corners[3])));
        if constexpr(Texels!=no_texels){
            // texture(): the four texels around the coordinate, interpolated by its four fraction bits per axis.
            const auto q=weigh(w0,w1,w2,q_corners),u_q=weigh(w0,w1,w2,u_corners),v_q=weigh(w0,w1,w2,v_corners);
            auto u=narrow(divide(u_q,q)),v=narrow(divide(v_q,q));
            const auto behind=not_positive(q);
            if(_mm_movemask_ps(behind)){
                u=_mm_or_ps(_mm_and_ps(behind,_mm_cvtepi32_ps(mask_u)),_mm_andnot_ps(behind,u));v=_mm_or_ps(_mm_and_ps(behind,_mm_cvtepi32_ps(mask_v)),_mm_andnot_ps(behind,v));
            }
            const auto sign=_mm_set1_ps(-0.0f),limit=_mm_set1_ps(1048576.0f);
            const auto bounded=_mm_and_ps(_mm_cmple_ps(_mm_andnot_ps(sign,u),limit),_mm_cmple_ps(_mm_andnot_ps(sign,v),limit));
            if(const auto far_away=inside&~unsigned(_mm_movemask_ps(bounded))){
                alignas(16) float us[4],vs[4];_mm_store_ps(us,u);_mm_store_ps(vs,v);
                for(unsigned lane=0;lane<4;++lane)if(far_away>>lane&1){us[lane]=bounded_texel(us[lane],t.width,t.clamp_u);vs[lane]=bounded_texel(vs[lane],t.height,t.clamp_v);}
                u=_mm_load_ps(us);v=_mm_load_ps(vs);
            }
            const auto across=split(u),down=split(v);const auto one=_mm_set1_epi32(1);
            const auto left=wrap(across.texel,mask_u,t.clamp_u),right=wrap(_mm_add_epi32(across.texel,one),mask_u,t.clamp_u);
            const auto top=texel_row(wrap(down.texel,mask_v,t.clamp_v)),bottom=texel_row(wrap(_mm_add_epi32(down.texel,one),mask_v,t.clamp_v));
            const auto left_column=texel_column(left),right_column=texel_column(right);
            // bilinear_rgba: a*16+(b-a)*f is at most 4080, exact modulo 2^16, and truncates after each axis.
            const auto mix=[](__m128i p,__m128i r,__m128i f){return _mm_srli_epi16(_mm_add_epi16(_mm_slli_epi16(p,4),_mm_mullo_epi16(_mm_sub_epi16(r,p),f)),4);};
            const auto spread=[](__m128i fraction){const auto pair=_mm_or_si128(fraction,_mm_slli_epi32(fraction,16));return Channels{_mm_unpacklo_epi32(pair,pair),_mm_unpackhi_epi32(pair,pair)};};
            const auto along=spread(across.fraction);
            const auto texel=each(mix,each(mix,texels(left_column,top,left),texels(right_column,top,right),along),each(mix,texels(left_column,bottom,left),texels(right_column,bottom,right),along),spread(down.fraction));
            // combine(): function 0 modulates (doubled RGB saturates later), 3 replaces.
            color=each([&](__m128i incoming,__m128i sample){
                auto rgb=sample,alpha=sample;
                if(t.function==0){
                    const auto product=_mm_mullo_epi16(_mm_add_epi16(incoming,_mm_set1_epi16(1)),sample);
                    alpha=_mm_srli_epi16(product,8);rgb=t.scale==2?_mm_min_epi16(_mm_srli_epi16(product,7),full):alpha;
                }
                return with_alpha(rgb,t.rgba?alpha:incoming);
            },color,texel);
        }
        if(state.secondary){
            Channels add{flat_secondary,flat_secondary};
            if(state.gouraud){
                add=interleave(byte_value(weigh(w0,w1,w2,secondary_corners[0])),byte_value(weigh(w0,w1,w2,secondary_corners[1])),byte_value(weigh(w0,w1,w2,secondary_corners[2])),zero);
                if(state.multiplier==2)add=each([](__m128i v){return _mm_add_epi16(v,v);},add);
            }
            color=each([&](__m128i v,__m128i more){return _mm_min_epi16(_mm_add_epi16(v,more),full);},color,add);
        }
        // From here on, fragment_live()'s tests and writes for this state.
        const auto packed=[](const Channels& v){return _mm_packus_epi16(v.low,v.high);};
        const auto colored=[&](__m128i value){return ~lane_bits(_mm_cmpeq_epi32(_mm_and_si128(value,rgb_bits),zero));};
        auto output=packed(color);counts.colored_inputs+=unsigned(std::popcount(inside&colored(output)));
        auto* const live=s.color+(std::size_t(y)*s.width+unsigned(x))*4;
        __m128i old;
        if(unsigned(x)+4<=s.width)old=_mm_loadu_si128(reinterpret_cast<const __m128i*>(live));
        else{alignas(16) unsigned values[4]{};std::memcpy(values,live,std::size_t(s.width-unsigned(x))*4);old=_mm_load_si128(reinterpret_cast<const __m128i*>(values));}
        const auto stencil=_mm_srli_epi32(old,24);
        auto written=inside,passed=inside;auto result=old;
        if(s.stencil_test){
            const auto accepted=stencil_passes(stencil_reference,_mm_and_si128(stencil,stencil_mask));
            result=select(accepted,with_stencil(old,stencil,s.stencil_ops>>8),with_stencil(old,stencil,s.stencil_ops));
            passed&=lane_bits(accepted)&lane_bits(visible);
        }else written=passed&=lane_bits(visible);
        if(state.fogged){
            const auto amount=whole_byte(weigh(w0,w1,w2,fog_corners)),pair=_mm_or_si128(amount,_mm_slli_epi32(amount,16));
            // Sums stay below 2^16, where multiplying by 0x8081 and shifting by 23 divides by 255 exactly.
            color=each([&](__m128i v,__m128i fog){
                const auto sum=_mm_add_epi16(_mm_mullo_epi16(v,fog),_mm_mullo_epi16(fog_color,_mm_sub_epi16(full,fog)));
                return with_alpha(_mm_srli_epi16(_mm_mulhi_epu16(sum,_mm_set1_epi16(short(0x8081))),7),v);
            },color,Channels{_mm_unpacklo_epi32(pair,pair),_mm_unpackhi_epi32(pair,pair)});
            if constexpr(Blend==no_blend)output=packed(color);
        }
        if constexpr(Blend!=no_blend)output=packed(each([&](__m128i source,__m128i target){
            const auto source_alpha=alphas(source);__m128i source_factor=source_alpha,target_factor=fixed_destination;
            if constexpr(Blend==alpha_blend)target_factor=_mm_sub_epi16(full,source_alpha);
            else if constexpr(Blend==other_blend){
                const auto factor=[&](unsigned kind,__m128i other,__m128i fixed){
                    switch(kind){case 0:return other;case 1:return _mm_sub_epi16(full,other);case 2:return source_alpha;case 3:return _mm_sub_epi16(full,source_alpha);
                    case 4:return alphas(target);case 5:return _mm_sub_epi16(full,alphas(target));default:return fixed;}
                };
                source_factor=factor(s.blend_register&15,target,fixed_source);target_factor=factor((s.blend_register>>4)&15,source,fixed_destination);
            }
            return with_alpha(_mm_add_epi16(blend_term(source,source_factor),blend_term(target,target_factor)),source);
        },color,channels(old)));
        output=select(write_mask,old,output);
        if(s.stencil_test)output=with_stencil(output,stencil,s.stencil_ops>>16);
        if(!written)return;
        counts.pixels+=unsigned(std::popcount(passed));counts.colored_pixels+=unsigned(std::popcount(passed&colored(output)));
        const auto passing=lane_mask(passed);
        result=select(passing,output,result);
        // Pixels this triangle may not touch are never stored, not even unchanged: past its columns another job may write.
        const bool owned=x+4<=x1;
        if(owned)_mm_storeu_si128(reinterpret_cast<__m128i*>(live),written==15?result:select(lane_mask(written),result,old));
        else{alignas(16) unsigned values[4];_mm_store_si128(reinterpret_cast<__m128i*>(values),result);for(unsigned lane=0;lane<4;++lane)if(written>>lane&1)std::memcpy(live+lane*4,values+lane,4);}
        if(s.depth_test&&s.depth_write&&passed){
            const auto value=select(passing,depth,stored_depth);
            if(owned&&depth_joined){
                const auto halves=_mm_srai_epi32(_mm_slli_epi32(value,16),16);_mm_storel_epi64(reinterpret_cast<__m128i*>(depth_live),_mm_packs_epi32(halves,halves));
            }else{
                alignas(16) unsigned values[4];_mm_store_si128(reinterpret_cast<__m128i*>(values),value);
                for(unsigned lane=0;lane<4;++lane)if(passed>>lane&1){const auto half=std::uint16_t(values[lane]);std::memcpy(depth_bytes(lane),&half,2);}
            }
        }
    };
    for(int y=first;y<last;++y){
        Doubles e[3];
        const auto place=[&](int skip){for(unsigned i=0;i<3;++i)e[i]=add(repeat(edges[i].row+edges[i].step*skip),edges[i].next);};
        const auto advance=[&]{for(unsigned i=0;i<3;++i)e[i]=add(e[i],edges[i].four);};
        const auto covered=[&]{return at_least(e[0],edges[0].threshold)&at_least(e[1],edges[1].threshold)&at_least(e[2],edges[2].threshold);};
        // Half-plane intersections are convex: a row's covered pixels are contiguous and start the first group.
        int x=x0;place(0);unsigned inside=covered();
        while(!inside&&(x+=4)<x1){advance();inside=covered();}
        if(inside&&!(inside&1)){x+=std::countr_zero(inside);place(x-x0);inside=covered();}
        while(x<x1){
            if(x1-x<4)inside&=(1u<<(x1-x))-1;
            if(!inside)break;
            shade(x,y,inside,e);
            if(inside!=15)break;
            x+=4;advance();inside=covered();
        }
        for(auto& i:edges)i.row+=i.row_step;
    }
    total.inputs+=counts.inputs;total.colored_inputs+=counts.colored_inputs;total.pixels+=counts.pixels;total.colored_pixels+=counts.colored_pixels;
    return true;
}
