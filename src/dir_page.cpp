#include <ufuse/dir_page.hpp>

#include <fuse_lowlevel.h>

namespace ufuse {

DirPage::DirPage(std::size_t size) : size_(size) {}

bool DirPage::Add(std::string_view name, Ino ino, mode_t mode, off_t next_off) {
    const std::string terminated{name};
    struct stat st {};
    st.st_ino = static_cast<ino_t>(ino);
    st.st_mode = mode;
    // libfuse ignores the request argument. With no buffer it only computes the size.
    const auto needed = fuse_add_direntry(nullptr, nullptr, 0, terminated.c_str(), &st, next_off);
    const auto used = data_.size();
    if (needed > size_ - used) {
        return false;
    }
    data_.resize(used + needed);
    fuse_add_direntry(nullptr, data_.data() + used, needed, terminated.c_str(), &st, next_off);
    return true;
}

}  // namespace ufuse
