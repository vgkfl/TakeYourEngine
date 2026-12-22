#pragma once
#include "CoastalMeter.hpp"
inline const tye::abi::CapabilityDescriptor tye_native_CoastalMeter{
    coastal::NativeMeterCapability,{"Coastal exposure",16},tye::render::NativeGpuPassApi::Version,
    sizeof(tye::render::NativeGpuPassApi),tye::render::NativeGpuPassApi::Contract,&coastal::NativeMeterApi};
