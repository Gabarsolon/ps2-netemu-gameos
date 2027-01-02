/* Opens one of webMAN's pages, for example "/pad.ps3?psbtn". Returns when webMAN has done what the page is for; below 0: an error. */
#pragma once
int webman_page(const char *page);
