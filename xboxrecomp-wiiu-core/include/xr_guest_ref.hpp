#ifndef XR_GUEST_REF_HPP
#define XR_GUEST_REF_HPP
#include "xr_icall.h"
#include <cstdlib>
#include <cstring>
#include <type_traits>

namespace xr {
/* Not a native pointer or an atomic RMW. Each operation goes through the
   LE guest bus; an invalid or unsupported access stops execution. */
template<class T> class GuestRef {
    static_assert(std::is_same<T,uint8_t>::value || std::is_same<T,uint16_t>::value ||
        std::is_same<T,uint32_t>::value || std::is_same<T,uint64_t>::value ||
        std::is_same<T,float>::value || std::is_same<T,double>::value,"unsupported guest type");
    XrMemory *mem_;
    uint32_t addr_;
    using Bits = typename std::conditional<sizeof(T)==8,uint64_t,
        typename std::conditional<sizeof(T)==4,uint32_t,
        typename std::conditional<sizeof(T)==2,uint16_t,uint8_t>::type>::type>::type;
public:
    GuestRef(XrMemory *mem,uint32_t addr):mem_(mem),addr_(addr){}
    operator T() const {
        uint64_t v=0;if(!xr_guest_load(mem_,addr_,sizeof(T),&v))std::abort();
        Bits b=static_cast<Bits>(v);T t;std::memcpy(&t,&b,sizeof t);return t;
    }
    T operator=(T t) const {
        Bits b;std::memcpy(&b,&t,sizeof b);if(!xr_guest_store(mem_,addr_,sizeof(T),b))std::abort();return t;
    }
    T operator=(const GuestRef &r) const {return *this=static_cast<T>(r);}
    T operator+=(T v) const {return *this=static_cast<T>(static_cast<T>(*this)+v);}
    T operator-=(T v) const {return *this=static_cast<T>(static_cast<T>(*this)-v);}
    T operator*=(T v) const {
        if constexpr(std::is_integral<T>::value)return *this=static_cast<T>(uint64_t(static_cast<T>(*this))*uint64_t(v));
        else return *this=static_cast<T>(static_cast<T>(*this)*v);
    }
    T operator&=(T v) const {return *this=static_cast<T>(static_cast<T>(*this)&v);}
    T operator|=(T v) const {return *this=static_cast<T>(static_cast<T>(*this)|v);}
    T operator^=(T v) const {return *this=static_cast<T>(static_cast<T>(*this)^v);}
    T operator++() const {return *this+=T(1);}
    T operator++(int) const {T old=*this;*this=static_cast<T>(old+T(1));return old;}
    T operator--() const {return *this-=T(1);}
    T operator--(int) const {T old=*this;*this=static_cast<T>(old-T(1));return old;}
    GuestRef *operator&() = delete;
    const GuestRef *operator&() const = delete;
};
inline XrGuestThread &current(OSThreadSpecificID slot){
    XrGuestThread *t=xr_guest_current(slot);if(!t)std::abort();return *t;
}
}
/* Opt-in macros for independently generated C++ sources. The external
   caller owns the OSThreadSpecific slot and must attach the guest thread. */
#ifdef XR_RECOMP_THREAD_SLOT
#define XR_THREAD (::xr::current(XR_RECOMP_THREAD_SLOT))
#define XR_MEM8(a) (::xr::GuestRef<uint8_t>(XR_THREAD.memory,(uint32_t)(a)))
#define XR_MEM16(a) (::xr::GuestRef<uint16_t>(XR_THREAD.memory,(uint32_t)(a)))
#define XR_MEM32(a) (::xr::GuestRef<uint32_t>(XR_THREAD.memory,(uint32_t)(a)))
#define XR_MEM64(a) (::xr::GuestRef<uint64_t>(XR_THREAD.memory,(uint32_t)(a)))
#define XR_MEMF(a) (::xr::GuestRef<float>(XR_THREAD.memory,(uint32_t)(a)))
#define XR_MEMD(a) (::xr::GuestRef<double>(XR_THREAD.memory,(uint32_t)(a)))
#endif
#endif
