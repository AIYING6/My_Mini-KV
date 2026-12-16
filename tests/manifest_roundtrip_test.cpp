#include <cstdlib>
#include "minikv/manifest.h"
#include "test_support.h"
int main(){
    auto dir=MakeTempDir("manifest");
    minikv::ManifestState s;
    MINIKV_CHECK(minikv::Manifest::LoadOrCreate(dir.string(),&s).ok());
    MINIKV_CHECK(s.next_file_number==1U && s.tables.empty());
    s.next_file_number=4U; s.last_sequence=99U;
    s.tables={{1U,0U,0U,0U,0U,"",""},{2U,0U,0U,0U,0U,"",""},{3U,0U,0U,0U,0U,"",""}};
    MINIKV_CHECK(minikv::Manifest::Save(dir.string(),s).ok());
    minikv::ManifestState r;
    MINIKV_CHECK(minikv::Manifest::LoadOrCreate(dir.string(),&r).ok());
    MINIKV_CHECK(r.next_file_number==4U && r.last_sequence==99U && r.tables.size()==3U);
    return EXIT_SUCCESS;
}
