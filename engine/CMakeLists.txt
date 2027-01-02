add_library(otaru_engine STATIC camera_filter.cpp paths.cpp paths_${OTARU_OS}.cpp npy.cpp colormath.cpp baked.cpp profile.cpp settings.cpp curves.cpp edit_layer.cpp film_marks.cpp film_light.cpp film_leak.cpp autoexposure.cpp precompute/filming.cpp precompute/develop.cpp precompute/printing.cpp precompute/scanning.cpp precompute/spatial.cpp precompute/grain.cpp gpu/vk.cpp gpu/card_use_${OTARU_OS}.cpp pipeline.cpp blur.cpp fft.cpp mist.cpp downscale.cpp white_balance.cpp lut_bake.cpp geometry.cpp scene_adjust.cpp lens.cpp transform.cpp lines.cpp mask.cpp mask_planes.cpp xtrans.cpp)
target_include_directories(otaru_engine PUBLIC ${CMAKE_SOURCE_DIR})
target_include_directories(otaru_engine PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(otaru_engine)
target_link_libraries(otaru_engine PUBLIC Vulkan::Vulkan)
if(WIN32)
    target_link_libraries(otaru_engine PRIVATE pdh)   # gpu/card_use_win.cpp
endif()
otaru_add_shaders(otaru_engine ${CMAKE_CURRENT_SOURCE_DIR}/shaders/expose.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/develop_a.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/develop_b.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/print_expose.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/print_develop.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scan_a.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scan_b.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/glare.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/compress_oklch.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/compress_cam16.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/encode.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/blur_fir.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/blur_fir_add.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/blur_iir.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/axpby.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/to_log.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/max_reduce.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/boost.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/fft_stockham.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/fft_line.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/mist_pad.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/mist_cols.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/mist_real.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/mist_mul.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/mist_blend.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/grain_sample.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/grain_usm.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/sum_reduce.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/downscale.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_curve.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/tone_curve.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/edit_layer.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/edit_detail.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/neutral.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/film_light.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/widen.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_adjust.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/min_filter.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/mask_stamp.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/mask_part.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/mask_blend.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_green.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_copy.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_again.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_lone.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_rb.comp
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_four.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_lab.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_drv.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_homo.comp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/xtrans_avg.comp)
