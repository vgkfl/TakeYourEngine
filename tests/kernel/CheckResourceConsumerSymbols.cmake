if(NOT DEFINED NM OR NOT DEFINED IMPORTER OR NOT DEFINED CONSUMER)
    message(FATAL_ERROR "NM, IMPORTER and CONSUMER are required")
endif()

foreach(binary IN ITEMS "${IMPORTER}" "${CONSUMER}")
    execute_process(
        COMMAND "${NM}" -a "${binary}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE symbols
        ERROR_VARIABLE diagnostic)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "nm failed for ${binary}: ${diagnostic}")
    endif()
    if(binary STREQUAL "${CONSUMER}" AND symbols MATCHES
       "generated_resource_data|AnimationResourceData|ResourceDataTraits|ResourceDataOf")
        message(FATAL_ERROR
            "Resource consumer contains a generated or handwritten Adapter symbol: ${binary}")
    endif()
    if(binary STREQUAL "${IMPORTER}" AND
       (NOT symbols MATCHES "generated_resource_data" OR
        NOT symbols MATCHES "AnimationResourceData"))
        message(FATAL_ERROR
            "Importer must contain its own generated and handwritten encoders: ${binary}")
    endif()
endforeach()
