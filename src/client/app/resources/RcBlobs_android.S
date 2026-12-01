// Android: coop.rc's RCDATA texts linked into libcoop.so (Windows reads them with FindResourceW). Keep in step with coop.rc.
    .section .rodata
    .balign 8
#define RC(sym, file) .global sym; sym: .incbin file; .global sym##_end; sym##_end:
RC(rc_microphone, "features/voice/ui/microphone.svg")
RC(rc_cutscene_ways, "features/story/cutscene-partner/cutscene_ways.txt")
RC(rc_cutscene_places, "features/story/cutscene-partner/cutscenes.txt")
// the Java text box, built by android/build.sh (javac + d8) into android/obj/java
RC(rc_textinput_dex, "obj/java/classes.dex")
