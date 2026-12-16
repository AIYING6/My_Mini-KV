#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "minikv/file_io.h"
#include "test_support.h"

int main() {
    namespace fs = std::filesystem;
    const auto path = fs::temp_directory_path() / "minikv_pread_test";
    {
        std::ofstream out(path);
        out << "abcdef";
    }

    std::unique_ptr<minikv::PreadRandomAccessFile> file;
    MINIKV_CHECK(minikv::PreadRandomAccessFile::Open(path.string(), &file).ok());
    char buffer[3]{};
    MINIKV_CHECK(file->Read(2, buffer, 3).ok());
    MINIKV_CHECK(std::string(buffer, 3) == "cde");

    const auto info = minikv::DetectIoBackend();
    MINIKV_CHECK(info.selected == "pread");
    fs::remove(path);
    return 0;
}
