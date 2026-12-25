# SPDX-License-Identifier: Apache-2.0
idf_component_register(SRCS "core/tts.cpp" "core/synth.cpp" INCLUDE_DIRS "core" "gen"
                       REQUIRES esp_timer heap freertos esp_rom esp_psram)
target_compile_definitions(${COMPONENT_LIB} PUBLIC CHIBI_MAPPED CHIBI_YOMI CHIBI_MAX_FRAMES=224)
target_compile_options(${COMPONENT_LIB} PRIVATE -O3 -ffast-math -fno-math-errno -fstack-usage)
