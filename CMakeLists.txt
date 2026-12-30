cmake_minimum_required(VERSION 3.10)
project(Trapdoor C)

set(NILLIB "/Users/tycho/work/nillib" CACHE PATH "nilLib sources")

add_application(Trapdoor
    src/td_app.c
    src/td_session.c
    src/td_keys.c
    src/td_cmds.c
    src/td_input.c
    src/td_shot.c
    src/td_files.c
    src/td_extra.c
    src/Trapdoor.r
    ${NILLIB}/src/td1/td1.c
    ${NILLIB}/src/packbits/packbits.c
    ${NILLIB}/src/samp/nl_samp.c
    ${NILLIB}/src/mactcp/mtcplisten.c
    ${NILLIB}/src/mac/nl_tm.c
    ${NILLIB}/src/mac/nl_front.c
    ${NILLIB}/src/mac/nl_crsr.c
    ${NILLIB}/src/mac/nl_scrap.c
    ${NILLIB}/src/mac/nl_ui.c
    ${NILLIB}/src/mac/nl_ae.c
    ${NILLIB}/src/mac/nl_osa.c
    ${NILLIB}/src/mac/nl_hfs.c
    ${NILLIB}/src/mac/nl_info.c
    ${NILLIB}/src/mac/nl_res.c
    ${NILLIB}/src/text/nl_match.c
    ${NILLIB}/src/rsrcfork/nl_rmap.c
    ${NILLIB}/src/mbin/nl_mbin.c
    TYPE "APPL"
    CREATOR "TrDr"
)

target_include_directories(Trapdoor PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${NILLIB}/include
    ${NILLIB}/src/mac
)
target_compile_options(Trapdoor PRIVATE -O2 -Wall)
