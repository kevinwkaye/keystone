# Keystone's patch to JUCE 8.0.4 (0.6.23), applied when JUCE is fetched.
#
# On Linux, JUCE's VST3 host shares one RunLoop::Impl between every hosted plugin
# (SharedResourcePointer) and destroys it when the last plugin goes. A file-descriptor callback
# it registered could still run after that and read the freed map: the intermittent pedal_bench
# crash on ARM64 (stack: RunLoop::Impl::registerEventHandler's lambda -> unordered_map
# operator[]), and the same could happen in Kaleidoscope when a pedal is put away. The Impl is
# now made once and never destroyed, so a late callback finds it still there.
set(f "${CMAKE_CURRENT_SOURCE_DIR}/modules/juce_audio_processors/format_types/juce_VST3PluginFormat.cpp")
file(READ "${f}" src)
string(FIND "${src}" "Keystone: never destroyed" done)
if(done GREATER -1)
    return()
endif()
set(old "    SharedResourcePointer<Impl> impl;")
string(FIND "${src}" "${old}" at)
if(at EQUAL -1)
    message(FATAL_ERROR "juce-vst3-runloop.cmake: RunLoop's impl line not found in ${f}")
endif()
string(REPLACE "${old}" "    // Keystone: never destroyed (cmake/juce-vst3-runloop.cmake)\n    static Impl* sharedImpl() { static Impl* i = new Impl(); return i; }\n    Impl* impl = sharedImpl();" src "${src}")
file(WRITE "${f}" "${src}")
message(STATUS "Patched JUCE's VST3 RunLoop (Keystone)")
