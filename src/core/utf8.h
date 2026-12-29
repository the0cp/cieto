#ifndef CIETO_UTF8_H
#define CIETO_UTF8_H

// Called for non-ASCII bytes only. Reject overlong encodings, surrogates and
// code points above U+10FFFF before copying the original UTF-8 bytes.
static inline int utf8Width(const char* s, const char* end){
    const unsigned char* b = (const unsigned char*)s;
    if(b[0] < 0xc2 || b[0] > 0xf4){
        return 0;
    }
    int width = b[0] < 0xe0 ? 2 : b[0] < 0xf0 ? 3 : 4;
    if(end - s < width){
        return 0;
    }
    for(int i = 1; i < width; i++){
        if((b[i] & 0xc0) != 0x80){
            return 0;
        }
    }
    if((b[0] == 0xe0 && b[1] < 0xa0) || (b[0] == 0xed && b[1] >= 0xa0) ||
       (b[0] == 0xf0 && b[1] < 0x90) || (b[0] == 0xf4 && b[1] >= 0x90)){
        return 0;
    }
    return width;
}

#endif
