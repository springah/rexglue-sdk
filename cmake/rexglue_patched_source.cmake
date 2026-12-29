# One source file of a vendored library, with a patch of ours.
#
# The library stays as its submodule has it: the file is copied into the build
# tree, the patch is applied to the copy, and the library's target builds the
# copy in place of its own file. So no submodule looks changed, configuring again
# starts from the original every time, and a new version of the library is patched
# (or refused) by the next configure.
#
#   rexglue_patch_target_source(<target>
#       ROOT  <the library's folder, which the patch's paths are relative to>
#       FILE  <the file, relative to ROOT; the only one the patch may change>
#       PATCH <the patch, as git format-patch writes it>
#       EXPECT <a text the file has only when patched>)
#
# Anything that does not fit ends the configure: a build never goes on without
# the patch.
function(rexglue_patch_target_source target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "ROOT;FILE;PATCH;EXPECT" "")
    set(original "${ARG_ROOT}/${ARG_FILE}")
    cmake_path(GET ARG_PATCH FILENAME patch_name)
    string(CONCAT advice
        "The build does not go on without it. If ${ARG_ROOT} was moved to another version: if that "
        "version has the change itself, take out the call of rexglue_patch_target_source "
        "(thirdparty/CMakeLists.txt) and leave what is defined after it. If not, make the patch anew.")

    foreach(needed "${original}" "${ARG_PATCH}")
        if(NOT EXISTS "${needed}")
            message(FATAL_ERROR "${patch_name}: ${needed} does not exist.\n${advice}")
        endif()
    endforeach()
    # Another version of either: configure again.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}" "${ARG_PATCH}")

    # An empty place, so that nothing of an earlier time is taken for a result.
    set(work "${CMAKE_CURRENT_BINARY_DIR}/patched/work/${target}")
    set(result "${CMAKE_CURRENT_BINARY_DIR}/patched/${target}/${ARG_FILE}")
    cmake_path(GET ARG_FILE PARENT_PATH file_dir)
    file(REMOVE_RECURSE "${work}")
    file(COPY "${original}" DESTINATION "${work}/${file_dir}")

    find_package(Git QUIET)
    if(NOT GIT_FOUND)
        message(FATAL_ERROR "${patch_name}: git is needed to apply it, and was not found.")
    endif()
    # GIT_DIR: the build tree is often inside a repository, where git apply leaves
    # out what is not below the current folder and says nothing. With a repository
    # that is not there it takes the paths as they are. --ignore-whitespace: a
    # checkout may have CR LF at its line ends.
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "GIT_DIR=${work}/none" --unset=GIT_WORK_TREE
            "${GIT_EXECUTABLE}" apply --ignore-whitespace "${ARG_PATCH}"
        WORKING_DIRECTORY "${work}"
        RESULT_VARIABLE failed
        OUTPUT_VARIABLE said
        ERROR_VARIABLE said)
    if(failed)
        message(FATAL_ERROR "${patch_name} cannot be applied to ${original}:\n${said}\n${advice}")
    endif()
    # Not on git's word alone: the text has to be there now, and not before.
    file(READ "${original}" before)
    file(READ "${work}/${ARG_FILE}" after)
    string(FIND "${before}" "${ARG_EXPECT}" in_before)
    string(FIND "${after}" "${ARG_EXPECT}" in_after)
    if(NOT in_before EQUAL -1 OR in_after EQUAL -1)
        message(FATAL_ERROR
            "${patch_name}: \"${ARG_EXPECT}\" should be in the patched ${ARG_FILE} and not in the "
            "original.\n${advice}")
    endif()
    # Written only when it differs, so configuring again builds nothing again.
    configure_file("${work}/${ARG_FILE}" "${result}" COPYONLY)

    get_target_property(aliased ${target} ALIASED_TARGET)
    if(aliased)
        set(target ${aliased})
    endif()
    get_target_property(sources ${target} SOURCES)
    list(FIND sources "${original}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "${patch_name}: ${target} does not build ${original}.\n${advice}")
    endif()
    list(REMOVE_AT sources ${at})
    list(APPEND sources "${result}")
    set_property(TARGET ${target} PROPERTY SOURCES "${sources}")
    # Its #include "..." are relative to where it came from.
    set_property(SOURCE "${result}" TARGET_DIRECTORY ${target}
        APPEND PROPERTY INCLUDE_DIRECTORIES "${ARG_ROOT}/${file_dir}")
    message(STATUS "${target}: ${ARG_FILE} is built with ${patch_name}")
endfunction()
