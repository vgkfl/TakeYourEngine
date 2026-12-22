#include "../../templates/EmptyProject/Source/Assets/DefaultWorld/ContentDefinitions.hpp"
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>
#include <iostream>
int main(){
    try{auto document=workspace::ContentDefinitions::NewDefaultContent();auto encoded=tye::scene_document::EncodeContentText(std::move(document));
        if(!encoded){std::cerr<<encoded.GetError().Message()<<'\n';return 1;}std::cout<<encoded.Value();return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
