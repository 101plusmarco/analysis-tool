cmake_minimum_required(VERSION 3.20)

# Compatibility safeguard for third-party FetchContent projects under CMake 4.x
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)
endif()
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()

project(fiskals_analysis_tool
    VERSION 0.1.0
    DESCRIPTION "Fiskal's Analysis Tool - Native Financial Analysis, Econometrics & Valuation Workbench"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
    add_compile_options(/utf-8 /bigobj /MP)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_definitions(NOMINMAX)
endif()

include(FetchContent)
option(FISKAL_BUILD_TESTS "Build Fiskal's Analysis Tool CTest unit tests" ON)

# Suppress third-party test targets (e.g. OpenXLSX/nowide) from polluting CTest
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)

# ==============================================================================
# Dependencies via FetchContent
# ==============================================================================

# 1. Eigen3 (header-only linear algebra)
FetchContent_Declare(
    eigen3
    GIT_REPOSITORY https://gitlab.com/libeigen/eigen.git
    GIT_TAG        3.4.0
    GIT_SHALLOW    TRUE
)
FetchContent_GetProperties(eigen3)
if(NOT eigen3_POPULATED)
    FetchContent_Populate(eigen3)
endif()
add_library(eigen3_iface INTERFACE)
target_include_directories(eigen3_iface SYSTEM INTERFACE ${eigen3_SOURCE_DIR})

# 2. OpenXLSX (native .xlsx reader/writer)
set(OPENXLSX_CREATE_DOCS OFF CACHE BOOL "" FORCE)
set(OPENXLSX_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(OPENXLSX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(OPENXLSX_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(OPENXLSX_ENABLE_LIBZIP OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    openxlsx
    GIT_REPOSITORY https://github.com/troldal/OpenXLSX.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(openxlsx)

# 3. Raylib
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_GAMES OFF CACHE BOOL "" FORCE)
set(CUSTOMIZE_BUILD OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    raylib
    GIT_REPOSITORY https://github.com/raysan5/raylib.git
    GIT_TAG        5.5
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(raylib)

# 4. Dear ImGui (docking branch)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        docking
    GIT_SHALLOW    TRUE
)
FetchContent_GetProperties(imgui)
if(NOT imgui_POPULATED)
    FetchContent_Populate(imgui)
endif()

# 5. ImPlot
FetchContent_Declare(
    implot
    GIT_REPOSITORY https://github.com/epezent/implot.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
)
FetchContent_GetProperties(implot)
if(NOT implot_POPULATED)
    FetchContent_Populate(implot)
endif()

# 6. rlImGui (Raylib backend for Dear ImGui)
FetchContent_Declare(
    rlimgui
    GIT_REPOSITORY https://github.com/raylib-extras/rlImGui.git
    GIT_TAG        main
    GIT_SHALLOW    TRUE
)
FetchContent_GetProperties(rlimgui)
if(NOT rlimgui_POPULATED)
    FetchContent_Populate(rlimgui)
endif()

# Build combined ImGui + ImPlot + rlImGui static library
add_library(imgui_bundle STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${implot_SOURCE_DIR}/implot.cpp
    ${implot_SOURCE_DIR}/implot_items.cpp
    ${rlimgui_SOURCE_DIR}/rlImGui.cpp
)
target_include_directories(imgui_bundle PUBLIC
    ${imgui_SOURCE_DIR}
    ${implot_SOURCE_DIR}
    ${rlimgui_SOURCE_DIR}
)
target_link_libraries(imgui_bundle PUBLIC raylib)
target_compile_definitions(imgui_bundle PUBLIC IMGUI_DEFINE_MATH_OPERATORS)

# ==============================================================================
# Core Library: src/data + src/quant (100% free of Raylib & ImGui)
# ==============================================================================
add_library(fiskal_core STATIC
    src/data/Dataset.cpp
    src/data/Parsers.cpp
    src/data/Exporters.cpp
    src/data/GoogleSheetsFetcher.cpp
    src/data/Transforms.cpp
    src/data/StataDta.cpp
    src/data/SampleDatasets.cpp
    src/quant/DescriptiveStats.cpp
    src/quant/WorkerPool.cpp
    src/quant/MathUtils.cpp
    src/quant/Econometrics.cpp
    src/quant/ForecastModels.cpp
    src/quant/VolatilityModels.cpp
    src/quant/MlForecasters.cpp
    src/quant/ValidationAndSim.cpp
    src/quant/RiskAnalytics.cpp
    src/quant/FactorAnalysis.cpp
    src/quant/PortfolioOpt.cpp
    src/quant/StatArb.cpp
    src/quant/CorporateFinance.cpp
    src/quant/ValuationDcf.cpp
    src/quant/FpaAnalytics.cpp
    src/quant/DerivativesAndRates.cpp
    src/quant/SignalsAndBacktest.cpp
    src/quant/StataEconometrics.cpp
    src/quant/StataEconometricsGlm.cpp
    src/quant/MacroEconometrics.cpp
    src/quant/CommandEngine.cpp
)
target_include_directories(fiskal_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(fiskal_core PUBLIC
    eigen3_iface
    OpenXLSX::OpenXLSX
)
if(MSVC)
    target_compile_options(fiskal_core PRIVATE /W4)
else()
    target_compile_options(fiskal_core PRIVATE -Wall -Wextra)
endif()

if(WIN32)
    target_link_libraries(fiskal_core PUBLIC winhttp)
else()
    find_package(CURL REQUIRED)
    target_link_libraries(fiskal_core PUBLIC CURL::libcurl)
endif()

# ==============================================================================
# Main GUI Application: fiskals_analysis_tool
# ==============================================================================
add_executable(fiskals_analysis_tool
    src/main.cpp
    src/ui/Theme.cpp
    src/ui/AppState.cpp
    src/ui/TopCommandBar.cpp
    src/ui/DataInspector.cpp
    src/ui/DataEtlWorkspace.cpp
    src/ui/ForecastLabWorkspace.cpp
    src/ui/RiskFactorsWorkspace.cpp
    src/ui/PortfolioStatArbWorkspace.cpp
    src/ui/CorporateDcfWorkspace.cpp
    src/ui/DerivativesRatesWorkspace.cpp
    src/ui/SignalsBacktestWorkspace.cpp
    src/ui/EconometricsWorkspace.cpp
    src/ui/WorkbenchShell.cpp
)
target_include_directories(fiskals_analysis_tool PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(fiskals_analysis_tool PRIVATE
    fiskal_core
    imgui_bundle
    raylib
)
if(MSVC)
    target_compile_options(fiskals_analysis_tool PRIVATE /W4)
else()
    target_compile_options(fiskals_analysis_tool PRIVATE -Wall -Wextra)
endif()
if(WIN32)
    # Windows native file dialog (GetOpenFileName / GetSaveFileName)
    target_link_libraries(fiskals_analysis_tool PRIVATE comdlg32)
    if(MINGW)
        # Self-contained portable Windows GUI binary (zero external MinGW runtime DLLs)
        target_link_options(fiskals_analysis_tool PRIVATE
            -static
            -static-libgcc
            -static-libstdc++
            $<$<CONFIG:Release>:-mwindows>
        )
    endif()
endif()

# ==============================================================================
# Unit Tests (CTest)
# ==============================================================================
if(FISKAL_BUILD_TESTS)
    enable_testing()
    add_executable(fiskal_tests
        tests/test_main.cpp
    )
    target_link_libraries(fiskal_tests PRIVATE fiskal_core)
    add_test(NAME fiskal_phase1_tests COMMAND fiskal_tests)

    add_executable(fiskal_phase2_tests
        tests/test_phase2.cpp
    )
    target_link_libraries(fiskal_phase2_tests PRIVATE fiskal_core)
    add_test(NAME fiskal_phase2_tests COMMAND fiskal_phase2_tests)

    add_executable(fiskal_phase3_tests
        tests/test_phase3.cpp
    )
    target_link_libraries(fiskal_phase3_tests PRIVATE fiskal_core)
    add_test(NAME fiskal_phase3_tests COMMAND fiskal_phase3_tests)

    add_executable(fiskal_phase4_tests
        tests/test_phase4.cpp
    )
    target_link_libraries(fiskal_phase4_tests PRIVATE fiskal_core)
    add_test(NAME fiskal_phase4_tests COMMAND fiskal_phase4_tests)

    add_executable(fiskal_phase5_tests
        tests/test_phase5.cpp
    )
    target_link_libraries(fiskal_phase5_tests PRIVATE fiskal_core)
    add_test(NAME fiskal_phase5_tests COMMAND fiskal_phase5_tests)

    add_executable(fiskal_audit_regressions
        tests/test_audit_regressions.cpp
    )
    target_link_libraries(fiskal_audit_regressions PRIVATE fiskal_core)
    if(MSVC)
        target_compile_options(fiskal_audit_regressions PRIVATE /W4)
    else()
        target_compile_options(fiskal_audit_regressions PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME fiskal_audit_regressions COMMAND fiskal_audit_regressions)

    add_executable(fiskal_econometrics_tests
        tests/test_econometrics.cpp
    )
    target_link_libraries(fiskal_econometrics_tests PRIVATE fiskal_core)
    if(MSVC)
        target_compile_options(fiskal_econometrics_tests PRIVATE /W4)
    else()
        target_compile_options(fiskal_econometrics_tests PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME fiskal_econometrics_tests COMMAND fiskal_econometrics_tests)
endif()
