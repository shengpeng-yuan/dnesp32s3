# For more information about build system see
# https://docs.espressif.com/projects/esp-idf/en/latest/api-guides/build-system.html
# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(LED)

# USB 声卡(UAC1)开关：TinyUSB 库与 esp_tinyusb 必须看到同一套 CFG_TUD_AUDIO 配置，
# 否则不同编译单元对音频描述符/结构体布局的理解不一致，会导致运行期错乱。
set(TUSB_UAC_DEFS
    CFG_TUD_AUDIO=1
    CFG_TUD_AUDIO_ENABLE_EP_OUT=1
    CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX=192
    CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ=1024)

foreach(uac_tgt __idf_espressif__tinyusb __idf_espressif__esp_tinyusb __idf_mod)
    if(TARGET ${uac_tgt})
        target_compile_definitions(${uac_tgt} PRIVATE ${TUSB_UAC_DEFS})
    endif()
endforeach()
