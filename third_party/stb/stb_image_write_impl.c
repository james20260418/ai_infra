// stb_image_write 的唯一实现单元（编译进 //third_party/stb:stb_image_write）。
// 所有用到 stbi_write_* 的库/测试链接该目标即可，不再各自定义实现宏
// （各自定义会在同一二进制里产生重复符号）。
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
