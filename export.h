#ifndef EXPORT_H
#define EXPORT_H

#include <string>

struct VoxData;

bool exportWav(const VoxData &vox, const std::string &path);
std::string msToTimestamp(int ms);
bool exportSrt(const VoxData &vox, const std::string &path);

#endif // EXPORT_H
