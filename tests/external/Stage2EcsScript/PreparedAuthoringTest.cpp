#include <Ecs/control/EcsWorld.hpp>
#include <EcsScript/base/EcsScriptWorld.hpp>
#include <cstring>
#include <stdexcept>

namespace {
int Pins=0,Started=0,DestroyedStarted=0,Discarded=0;
struct Data {float Amount=1;TyeEcsEntityRefV1 Target{};bool Running=false;};
void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
std::uint32_t Read(const void* p,std::uint64_t id,TyeScriptValueV1* out){
    const auto& data=*static_cast<const Data*>(p);*out={};
    if(id==1){out->Kind=TYE_SCRIPT_FLOAT;out->Vector[0]=data.Amount;return 1;}
    if(id==2){out->Kind=TYE_SCRIPT_ENTITY;out->Entity=data.Target;return 1;}
    return 0;
}
std::uint32_t Write(void* p,std::uint64_t id,const TyeScriptValueV1* value){
    auto& data=*static_cast<Data*>(p);
    if(id==1 && value->Kind==TYE_SCRIPT_FLOAT){data.Amount=value->Vector[0];return 1;}
    if(id==2 && value->Kind==TYE_SCRIPT_ENTITY){data.Target=value->Entity;return 1;}
    return 0;
}
TyeEcsScriptTypeV1 Type(){
    static const TyeScriptFieldV1 fields[]{
        {1,TYE_SCRIPT_FLOAT,0,"Amount",0,0}, // readonly author data must still restore.
        {2,TYE_SCRIPT_ENTITY,1,"Target",0,0}};
    static const TyeScriptAuthoringV1 author{sizeof(TyeScriptAuthoringV1),2,fields,"Counter","Counter.hpp",&Read,&Write};
    TyeEcsScriptTypeV1 type{};type.StructSize=sizeof(type);type.TypeId=42;type.ContractHash=99;type.Version=1;
    type.OwnerModuleGeneration=1;type.OwnerCodeGeneration=1;type.CodeContext=&Pins;
    type.RetainCode=[](void*){++Pins;return std::uint32_t{1};};type.ReleaseCode=[](void*){--Pins;};
    type.Create=[](TyeEcsEntityV1)->void*{try{return new Data;}catch(...){return nullptr;}};
    type.Destroy=[](void* p){const auto* data=static_cast<Data*>(p);if(data->Running)++DestroyedStarted;else ++Discarded;delete data;};
    type.Tick=[](void* p,const TyeEcsScriptFrameV1*){auto& data=*static_cast<Data*>(p);if(!data.Running){data.Running=true;++Started;}data.Amount+=1;return std::uint32_t{1};};
    type.Authoring=&author;return type;
}
float Amount(tye::ecs_script::World& scripts,TyeEcsScriptInstanceV1 handle){
    TyeScriptValueV1 value{};Check(scripts.ReadValue(handle,1,&value)==0,"read script value");return value.Vector[0];
}
}
int main(){
    {
        tye::ecs::World ecs(5,2);tye::ecs_script::World scripts(5,2);
        auto type=Type();Check(scripts.RegisterType(&type)==0 && Pins==1,"register real owner descriptor");
        TyeEcsEntityV1 a{},b{};Check(ecs.QueueCreate({},&a)==0 && ecs.QueueCreate({},&b)==0 && ecs.Commit()==0,"seed two content entities");
        TyeEcsScriptInstanceV1 first{},other{};
        Check(scripts.AttachReferenced(&tye::ecs::ReadApi(),&tye::ecs::EntityRefApi(),&ecs,42,a,&first)==0 &&
            scripts.AttachReferenced(&tye::ecs::ReadApi(),&tye::ecs::EntityRefApi(),&ecs,42,b,&other)==0,"seed content scripts");
        Check(scripts.Tick(tye::ecs::ReadApi(),tye::ecs::WriteApi(),&ecs,&tye::ecs::EntityRefApi())==0 && Started==2,"start initial scripts");
        const auto& ea=tye::ecs::AuthoringApi();const auto& sa=tye::ecs_script::AuthoringApi();
        TyeEcsAuthoringTokenV1 et{};TyeScriptAuthoringTokenV1 st{};TyeEcsEntityV1 added{};
        Check(ea.Begin(&ecs,&et)==0 && ea.Seal(&ecs,et)==0,"prepare selective script removal ECS");
        const TyeScriptAuthoringRemovalV1 foreignRemoval{b,42},missingRemoval{a,43},removal{a,42};
        const TyeScriptAuthoringRemovalV1 duplicateRemovals[]{removal,removal};
        Check(sa.Prepare(&scripts,&ea,&ecs,et,&a,1,nullptr,0,&foreignRemoval,1,&st)!=0 &&
            sa.Prepare(&scripts,&ea,&ecs,et,&a,1,nullptr,0,&missingRemoval,1,&st)!=0 &&
            sa.Prepare(&scripts,&ea,&ecs,et,&a,1,nullptr,0,duplicateRemovals,2,&st)!=0 &&
            scripts.Alive(first) && scripts.Alive(other) && Started==2 && DestroyedStarted==0,
            "scoped script removal accepted a foreign/missing/duplicate pair or changed live states");
        Check(sa.Prepare(&scripts,&ea,&ecs,et,&a,1,nullptr,0,&removal,1,&st)==0 && scripts.Alive(first) &&
            sa.Abort(&scripts,st)==0 && ea.Abort(&ecs,et)==0 && scripts.Alive(first) && Amount(scripts,first)==2 && scripts.Alive(other),
            "aborting selective script retirement changed the original instance or another content member");
        Check(ea.Begin(&ecs,&et)==0 && ea.Create(&ecs,et,&added)==0 && ea.Destroy(&ecs,et,a)==0 && ea.Seal(&ecs,et)==0,"prepare content replacement ECS");
        TyeEcsEntityRefV1 ref{};Check(ea.Reference(&ecs,et,added,&ref)==0,"prepared script reference");
        const TyeEcsEntityV1 scope[]{a,added};
        TyeScriptAuthoringFieldV1 fields[2]{};fields[0].Id=1;fields[0].Value.Kind=TYE_SCRIPT_FLOAT;fields[0].Value.Vector[0]=100;
        fields[1].Id=2;fields[1].Value.Kind=TYE_SCRIPT_ENTITY;fields[1].Value.Entity=ref;
        TyeScriptAuthoringInstanceV1 row{added,ref,42,99,1,1,fields,2};
        Check(sa.Prepare(&scripts,&ea,&ecs,et,scope,2,&row,1,nullptr,0,&st)==0,"prepare scoped scripts");
        Check(scripts.Alive(first) && scripts.Alive(other) && Amount(scripts,first)==2 && Amount(scripts,other)==2 && Started==2 && DestroyedStarted==0,"prepare ran callbacks or changed live script state");
        Check(sa.Abort(&scripts,st)==0 && ea.Abort(&ecs,et)==0 && scripts.Alive(first) && Discarded==1,"abort did not preserve live states");
        Check(ea.Begin(&ecs,&et)==0 && ea.Create(&ecs,et,&added)==0 && ea.Destroy(&ecs,et,a)==0 && ea.Seal(&ecs,et)==0,"prepare second replacement");
        const TyeEcsEntityV1 secondScope[]{a,added};
        Check(ea.Reference(&ecs,et,added,&ref)==0,"second reference");row.Entity=added;row.Reference=ref;fields[1].Value.Entity=ref;
        Check(sa.Prepare(&scripts,&ea,&ecs,et,secondScope,2,&row,1,nullptr,0,&st)==0 && sa.Ready(&scripts,st)==0,"prepare second scripts");
        Check(ea.Adopt(&ecs,et)==0 && sa.Adopt(&scripts,st)==0 && DestroyedStarted==0,"adoption ran retirement callbacks");
        Check(sa.Abort(&scripts,st)!=0 && sa.Finish(&scripts,st)==0 && DestroyedStarted==1,"finish did not retire only replaced state");
        Check(!scripts.Alive(first) && scripts.Alive(other) && Amount(scripts,other)==2 && scripts.Count()==2,"scoped adoption replaced unrelated script instances");
        std::uint32_t count=0;TyeScriptInstanceInfoV1 info{};
        Check(sa.ReadScope(&scripts,&added,1,nullptr,0,&count)==TYE_ECS_SCRIPT_BUSY_V1 && count==1,"scope count query");
        Check(sa.ReadScope(&scripts,&added,1,&info,1,&count)==0 && Amount(scripts,info.Instance)==100,"readonly author value did not restore");
        Check(ea.Begin(&ecs,&et)==0 && ea.Seal(&ecs,et)==0,"prepare cross-reference rejection ECS");
        TyeEcsEntityRefV1 foreign{};Check(ecs.GetRef(b,&foreign)==0,"foreign reference");fields[1].Value.Entity=foreign;
        Check(sa.Prepare(&scripts,&ea,&ecs,et,&added,1,&row,1,nullptr,0,&st)!=0 && scripts.Alive(other) && Amount(scripts,other)==2,"cross-content script reference was accepted");
        Check(ea.Abort(&ecs,et)==0,"abort rejected scope ECS");
        Check(scripts.Tick(tye::ecs::ReadApi(),tye::ecs::WriteApi(),&ecs,&tye::ecs::EntityRefApi())==0 && Started==3 && Amount(scripts,other)==3,"unrelated started state was reconstructed");
        Check(ea.Begin(&ecs,&et)==0 && ea.Destroy(&ecs,et,added)==0 && ea.Seal(&ecs,et)==0,"prepare content unload");
        Check(sa.Prepare(&scripts,&ea,&ecs,et,&added,1,nullptr,0,nullptr,0,&st)==0 && ea.Adopt(&ecs,et)==0 && sa.Adopt(&scripts,st)==0 && sa.Finish(&scripts,st)==0,"unload scoped scripts");
        Check(scripts.Count()==1 && scripts.Alive(other) && Amount(scripts,other)==3,"unload changed unrelated content");
    }
    Check(Pins==0 && DestroyedStarted==3,"script state/code did not retire");
    return 0;
}
