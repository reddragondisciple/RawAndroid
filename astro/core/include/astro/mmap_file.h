#pragma once

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <string>

namespace astro {

// Read-only memory mapping of a headerless uint16 raster file.
class MappedU16 {
public:
    MappedU16() = default;
    ~MappedU16() { close(); }
    MappedU16(const MappedU16&) = delete;
    MappedU16& operator=(const MappedU16&) = delete;

    bool open(const std::string& path, size_t count, std::string& err) {
        close();
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) {
            err = "cannot open " + path;
            return false;
        }
        struct stat st;
        if (fstat(fd_, &st) != 0 || static_cast<size_t>(st.st_size) < count * sizeof(uint16_t)) {
            err = "file is missing or truncated: " + path;
            close();
            return false;
        }
        bytes_ = count * sizeof(uint16_t);
        void* p = ::mmap(nullptr, bytes_, PROT_READ, MAP_PRIVATE, fd_, 0);
        if (p == MAP_FAILED) {
            err = "mmap failed: " + path;
            close();
            return false;
        }
        // Hint sequential access; the OS still caches pages on demand.
        ::madvise(p, bytes_, MADV_SEQUENTIAL);
        ptr_ = static_cast<const uint16_t*>(p);
        return true;
    }

    void close() {
        if (ptr_) {
            ::munmap(const_cast<uint16_t*>(ptr_), bytes_);
            ptr_ = nullptr;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        bytes_ = 0;
    }

    const uint16_t* data() const { return ptr_; }

private:
    int fd_ = -1;
    const uint16_t* ptr_ = nullptr;
    size_t bytes_ = 0;
};

}  // namespace astro
