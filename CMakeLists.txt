# Generated Cmake Pico project file

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Initialise pico_sdk from installed location
# (note this can come from environment, CMake cache etc)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.2.0)
set(toolchainVersion 14_2_Rel1)
set(picotoolVersion 2.2.0-a4)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
set(PICO_BOARD pico2_w CACHE STRING "Board type")

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(SatRotorCtrl C CXX ASM)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# Add executable. Default name is the project name, version 0.1

add_executable(SatRotorCtrl
        SatRotorCtrl.c
        web_server.c
        mongoose.c
)

pico_set_program_name(SatRotorCtrl "SatRotorCtrl")
pico_set_program_version(SatRotorCtrl "0.2")

# USB CDC for debug terminal; UART stdio disabled
pico_enable_stdio_uart(SatRotorCtrl 0)
pico_enable_stdio_usb(SatRotorCtrl 1)

target_link_libraries(SatRotorCtrl
        pico_stdlib
        hardware_watchdog
        pico_cyw43_arch_none
        pico_unique_id
        pico_rand
)

target_include_directories(SatRotorCtrl PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
)

# Default stack is 2 KB; Mongoose + TinyUSB + CYW43 IRQs need more headroom.
# 0x1000 is the max that fits the RP2350 SCRATCH_Y bank where crt0 puts the stack.
target_compile_definitions(SatRotorCtrl PRIVATE
        PICO_STACK_SIZE=0x1000
)
# MG_ARCH is defined in mongoose_config.h (numeric 11 = MG_ARCH_PICOSDK)

# Redirect cyw43_delay_ms/us to our busy_wait wrapper (see SatRotorCtrl.c)
target_link_options(SatRotorCtrl PRIVATE
    -Wl,--wrap=cyw43_delay_ms
    -Wl,--wrap=cyw43_delay_us
    -Wl,--wrap=cyw43_spi_init
    -Wl,--wrap=read_reg_u32_swap
    -Wl,--wrap=cyw43_arch_init
)

pico_add_extra_outputs(SatRotorCtrl)

