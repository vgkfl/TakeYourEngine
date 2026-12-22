foreach(required BUILD_DIR SOURCE_DIR CONSUMER_SOURCE RUNNER SERVICE CXX_COMPILER SHARED_SUFFIX
        CONSUMER_BUILD_TYPE CONSUMER_CXX_FLAGS CONSUMER_SHARED_LINKER_FLAGS
        CONSUMER_OSX_SYSROOT CONSUMER_OSX_ARCHITECTURES CONSUMER_OSX_DEPLOYMENT_TARGET)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()
set(prefix "${BUILD_DIR}/location-sdk-install/prefix")
string(SHA256 consumer_profile "${CXX_COMPILER}|${CONSUMER_BUILD_TYPE}|${CONSUMER_CXX_FLAGS}|${CONSUMER_SHARED_LINKER_FLAGS}|${CONSUMER_OSX_SYSROOT}|${CONSUMER_OSX_ARCHITECTURES}|${CONSUMER_OSX_DEPLOYMENT_TARGET}")
string(SUBSTRING "${consumer_profile}" 0 16 consumer_profile)
# Never reuse a consumer cache from a different SDK/toolchain profile.
set(consumer "${BUILD_DIR}/location-sdk-install/consumer-${consumer_profile}")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --prefix "${prefix}" --component ModuleSdk
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "SDK installation failed")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${CONSUMER_SOURCE}" -B "${consumer}"
    "-DCMAKE_PREFIX_PATH=${prefix}" "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}"
    "-DCMAKE_BUILD_TYPE=${CONSUMER_BUILD_TYPE}"
    "-DCMAKE_CXX_FLAGS=${CONSUMER_CXX_FLAGS}"
    "-DCMAKE_SHARED_LINKER_FLAGS=${CONSUMER_SHARED_LINKER_FLAGS}"
    "-DCMAKE_OSX_SYSROOT=${CONSUMER_OSX_SYSROOT}"
    "-DCMAKE_OSX_ARCHITECTURES=${CONSUMER_OSX_ARCHITECTURES}"
    "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CONSUMER_OSX_DEPLOYMENT_TARGET}"
    -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DFETCHCONTENT_UPDATES_DISCONNECTED=ON
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK consumer configuration failed")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${consumer}" -j2 RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK consumer build failed")
endif()
execute_process(COMMAND "${RUNNER}" "${SERVICE}" "${consumer}/bin/liblocation_sdk_source_fixture${SHARED_SUFFIX}" sdk
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK Named execution failed: ${result}")
endif()
execute_process(COMMAND "${RUNNER}" "${SERVICE}" "${consumer}/bin/liblocation_sdk_source_fixture${SHARED_SUFFIX}" sdk-launcher
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK Launcher execution failed: ${result}")
endif()
execute_process(COMMAND "${RUNNER}" "${SERVICE}" "${consumer}/bin/liblocation_sdk_source_fixture${SHARED_SUFFIX}" sdk-restore
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK candidate Restore failed: ${result}")
endif()
execute_process(COMMAND "${RUNNER}" "${SERVICE}" "${consumer}/bin/liblocation_sdk_source_fixture${SHARED_SUFFIX}" sdk-quiesce
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK Quiesce/Capture failed: ${result}")
endif()
execute_process(COMMAND "${RUNNER}" "${SERVICE}" "${consumer}/bin/liblocation_sdk_source_fixture${SHARED_SUFFIX}" control
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK common/located Control binding failed: ${result}")
endif()
execute_process(COMMAND "${RUNNER}" "${SERVICE}" "${consumer}/bin/liblocation_sdk_source_fixture${SHARED_SUFFIX}" topology
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK common Source installation/retirement failed: ${result}")
endif()
execute_process(COMMAND "${RUNNER}" "${SERVICE}" "${consumer}/bin/liblocation_sdk_source_fixture${SHARED_SUFFIX}" loaded-sdk
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Installed SDK normal loader/Coordinator/Executor chain failed: ${result}")
endif()
