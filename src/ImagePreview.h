#ifndef IMAGEPREVIEW_H
#define IMAGEPREVIEW_H

#include <list>
#include <string>

bool PreviewD71(const unsigned char* image, unsigned size, std::list<std::string>& lines);
bool PreviewIMD(const unsigned char* image, unsigned size, std::list<std::string>& lines);

#endif
