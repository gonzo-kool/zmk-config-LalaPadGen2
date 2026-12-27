SECTION_PROLOGUE(.crashrec,(NOLOAD),)
{
	. += 256; /* 先頭は MBR が書き換えるので空ける */
	KEEP(*(.crashrec))
} GROUP_LINK_IN(RAMABLE_REGION)
