#include "FBX/tests/FbxTestSupport.hpp"
#include "FBX/include/Data/tye/fbx/FbxData.hpp"
#include <cmath>
#include <iostream>

int main(){
    try{
        using namespace tye::fbx_test;
        const std::string source=R"(; FBX 7.4.0 project file
FBXHeaderExtension: { FBXHeaderVersion: 1003
 FBXVersion: 7400
}
GlobalSettings: { Version: 1000
 Properties70: {
 P: "UpAxis", "int", "Integer", "",1
 P: "UpAxisSign", "int", "Integer", "",1
 P: "FrontAxis", "int", "Integer", "",2
 P: "FrontAxisSign", "int", "Integer", "",1
 P: "CoordAxis", "int", "Integer", "",0
 P: "CoordAxisSign", "int", "Integer", "",1
 P: "UnitScaleFactor", "double", "Number", "",100
 }
}
Objects: {
 Geometry: 10, "Geometry::Triangle", "Mesh" {
  Vertices: *9 { a: 0,0,0,1,0,0,0,1,0 }
  PolygonVertexIndex: *3 { a: 0,1,-3 }
  LayerElementNormal: 0 { Version: 101
   Name: ""
   MappingInformationType: "ByPolygonVertex"
   ReferenceInformationType: "Direct"
   Normals: *9 { a: 0,0,1,0,0,1,0,0,1 }
  }
  Layer: 0 { Version: 100
   LayerElement: { Type: "LayerElementNormal"
    TypedIndex: 0
   }
  }
 }
 Model: 20, "Model::Rotated", "Mesh" {
  Version: 232
  Properties70: {
   P: "Lcl Translation", "Lcl Translation", "", "A",5,7,9
   P: "Lcl Rotation", "Lcl Rotation", "", "A",0,0,90
   P: "Lcl Scaling", "Lcl Scaling", "", "A",2,3,1
  }
 }
 Model: 21, "Model::Mirrored", "Mesh" {
  Version: 232
  Properties70: {
   P: "Lcl Translation", "Lcl Translation", "", "A",-5,0,0
   P: "Lcl Scaling", "Lcl Scaling", "", "A",-1,1,1
  }
 }
}
Connections: {
 C: "OO",10,20
 C: "OO",10,21
 C: "OO",20,0
 C: "OO",21,0
}
)";
        TyeResourceImporterV1 importer{};importer.StructSize=sizeof(importer);TyeResourceCatalogV1 catalog{};catalog.StructSize=sizeof(catalog);TyeResourceError error{};
        if(!TYE_GetResourceImporterV1(&importer,&error)||!TYE_GetResourceCatalogV1(&catalog,&error))throw std::runtime_error("FBX tables missing");
        struct Release{TyeResourceImporterV1& I;TyeResourceCatalogV1& C;~Release(){I.Release(I.Context);C.Release(C.Context);}} release{importer,catalog};
        Sink sink;const auto api=SinkApi(sink);const std::string path="static.fbx";
        const TyeResourceImportRequestV1 request{sizeof(TyeResourceImportRequestV1),TYE_RESOURCE_IMPORTER_VERSION,
            {path.data(),path.size()},{path.data(),path.size()},{source.data(),source.size()},nullptr,nullptr};
        if(!importer.Import(importer.Context,&request,&api,&error))throw std::runtime_error(error.Message);
        if(sink.Outputs.size()!=2)throw std::runtime_error("Static geometry must publish Mesh and Material only");
        Decoded<tye::fbx_data::Mesh> decoded(catalog,Find(sink,"Mesh"));const auto& mesh=decoded.value();
        if(mesh.Vertices.size()!=6||mesh.Indices.size()!=6||mesh.SubMeshes.size()!=2)throw std::runtime_error("Mesh instances were lost");
        float low[3]{100,100,100},high[3]{-100,-100,-100};
        for(const auto& v:mesh.Vertices){const float xyz[]{v.Position.X,v.Position.Y,v.Position.Z};
            for(unsigned a=0;a<3;++a){low[a]=std::min(low[a],xyz[a]);high[a]=std::max(high[a],xyz[a]);}
            if(std::abs(v.Normal.Z-1)>1e-5f)throw std::runtime_error("Static normals changed");}
        const float expectedLow[]{-6,0,0},expectedHigh[]{5,9,9};
        for(unsigned a=0;a<3;++a)if(std::abs(low[a]-expectedLow[a])>1e-5f||std::abs(high[a]-expectedHigh[a])>1e-5f)
            throw std::runtime_error("Static node translation/rotation/scale or unit conversion lost");
        for(unsigned i=0;i<mesh.Indices.size();i+=3){const auto a=mesh.Vertices[mesh.Indices[i]].Position,b=mesh.Vertices[mesh.Indices[i+1]].Position,c=mesh.Vertices[mesh.Indices[i+2]].Position;
            if((b.X-a.X)*(c.Y-a.Y)-(b.Y-a.Y)*(c.X-a.X)<=0)throw std::runtime_error("Mirrored static winding flipped");}
        std::cout<<"Static FBX: instances, transformed bounds, normals, mirrored winding and no fake skeleton passed.\n";
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
