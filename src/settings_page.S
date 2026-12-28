// web/audio-switch.html, as it is, in flash

.syntax unified
.section .rodata.settings_page, "a"
.balign 4
.global settings_page
settings_page:
.incbin SETTINGS_PAGE_FILE
.global settings_page_end
settings_page_end:
