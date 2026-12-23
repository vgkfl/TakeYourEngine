#pragma once
#include <Ui/include/Data/tye/ui/Components.hpp>
#include <Ecs/include/Support/tye/ecs/ComponentFieldAccess.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <tuple>

namespace tye::ui::components {
namespace fields=ecs::data;
inline bool Unit(float v) noexcept {return std::isfinite(v) && v>=0 && v<=1;}
inline bool Positive(float v) noexcept {return std::isfinite(v) && v>=1 && v<=8192;}
inline bool Color(const float (&v)[3]) noexcept {return Unit(v[0]) && Unit(v[1]) && Unit(v[2]);}
template<std::size_t N> inline bool String(const char (&v)[N]) noexcept {
    std::string_view text;return fields::ReadUtf8(v,N,text);
}
inline bool Valid(const Canvas& v) noexcept {
    return v.Enabled<=1 && Positive(v.ReferenceWidth) && Positive(v.ReferenceHeight) && v.ScaleMode<=1 && v.Modal<=1;
}
inline bool Valid(const RectTransform& v) noexcept {
    const float positions[]{v.PositionX,v.PositionY,v.Width,v.Height};
    for(float x:positions)if(!std::isfinite(x) || std::abs(x)>65536)return false;
    return Unit(v.AnchorMinX) && Unit(v.AnchorMinY) && Unit(v.AnchorMaxX) && Unit(v.AnchorMaxY) &&
        v.AnchorMinX<=v.AnchorMaxX && v.AnchorMinY<=v.AnchorMaxY && Unit(v.PivotX) && Unit(v.PivotY) &&
        v.Width>=0 && v.Height>=0 && v.Visible<=1;
}
inline bool Spacing(float v) noexcept {return std::isfinite(v) && v>=0 && v<=4096;}
inline bool Valid(const UiLayout& v) noexcept {
    return v.Mode<=4 && Spacing(v.Gap) && v.Columns>=1 && v.Columns<=1024;
}
inline bool Valid(const UiSlot& v) noexcept {
    return Spacing(v.MarginX) && Spacing(v.MarginY) && Spacing(v.Grow) && v.AlignX<=3 && v.AlignY<=3;
}
inline bool Valid(const UiBinding& v) noexcept {
    return String(v.Source) && String(v.Text) && String(v.Visible) && String(v.Progress) &&
        String(v.Fill) && String(v.Interactable) && String(v.Event);
}
inline bool Valid(const UiStyle& v) noexcept {
    return Color(v.Background) && Unit(v.BackgroundAlpha) && Color(v.Border) && Unit(v.BorderAlpha) &&
        std::isfinite(v.BorderWidth) && v.BorderWidth>=0 && v.BorderWidth<=256 &&
        std::isfinite(v.CornerRadius) && v.CornerRadius>=0 && v.CornerRadius<=4096 &&
        std::isfinite(v.Padding) && v.Padding>=0 && v.Padding<=4096 && Unit(v.Opacity);
}
inline bool Valid(const UiText& v) noexcept {
    if(!String(v.Value) || !String(v.FontFamily) || !v.FontFamily[0] || !Positive(v.FontSize) || v.FontSize>512 ||
        !Color(v.Color) || !Unit(v.Alpha) || v.Alignment>2)return false;
    for(char c:std::string_view(v.FontFamily))if(!((c>='a' && c<='z') || (c>='0' && c<='9') || c=='-' || c=='_'))return false;
    return true;
}
inline bool Valid(const UiImage& v) noexcept {return String(v.Source) && Unit(v.Opacity);}
inline bool Valid(const UiButton& v) noexcept {
    return v.Interactable<=1 && String(v.Action) && Color(v.Normal) && Color(v.Hover) && Color(v.Pressed);
}
inline bool Range(float low,float high,float value) noexcept {
    return std::isfinite(low) && std::isfinite(high) && std::isfinite(value) &&
        std::abs(low)<=1e9f && std::abs(high)<=1e9f && high>low && value>=low && value<=high;
}
inline bool Valid(const UiProgressBar& v) noexcept {return Range(v.Minimum,v.Maximum,v.Value) && Color(v.Fill);}
inline bool Valid(const UiInputField& v) noexcept {
    return String(v.Value) && String(v.Placeholder) && String(v.Action) && v.MaxLength>0 && v.MaxLength<=255 &&
        std::string_view(v.Value).size()<=v.MaxLength && v.Password<=1 && v.Interactable<=1;
}
inline bool Valid(const UiScrollView& v) noexcept {return v.Horizontal<=1 && v.Vertical<=1;}
inline bool Valid(const UiToggle& v) noexcept {return v.Checked<=1 && v.Interactable<=1 && String(v.Action);}
inline bool Valid(const UiSlider& v) noexcept {
    return Range(v.Minimum,v.Maximum,v.Value) && std::isfinite(v.Step) && v.Step>0 && v.Step<=v.Maximum-v.Minimum &&
        v.Interactable<=1 && String(v.Action);
}

inline bool Valid(const UiTheme& v) noexcept {
    UiText font;std::memcpy(font.FontFamily,v.FontFamily,sizeof(font.FontFamily));
    return Valid(font) && std::isfinite(v.FontScale) && v.FontScale>=.25f && v.FontScale<=4 &&
        Color(v.Text) && Color(v.Secondary) && Color(v.Panel) && Color(v.Button) &&
        Color(v.Hover) && Color(v.Pressed) && Color(v.Progress);
}
inline bool Valid(const UiThemeOverride& v) noexcept {
    return v.LocalFont<=1 && v.LocalColor<=1 && v.Secondary<=1 && v.LocalButton<=1 &&
        v.LocalProgress<=1 && v.UsePanel<=1;
}
inline bool Valid(const UiPrefabSlot& v) noexcept {return String(v.Outlet) && String(v.Mount);}
template<class T>struct UiDefinition;
template<class T>constexpr const char* ComponentHelp();
#define TYE_UI_FIELD(T,M,K,I) fields::Field{#M,fields::FieldKind::K,offsetof(T,M),I,true}
#define TYE_UI_TEXT(T,M,I) fields::Field{#M,fields::FieldKind::Utf8,offsetof(T,M),I,true,false,sizeof(T::M)}
#define TYE_UI_DEF(T,S,N,...) template<>struct UiDefinition<T> { \
    static constexpr auto StableName="tye.ui." S;static constexpr auto Name=N; \
    static constexpr auto Type=MakeTypeId(StableName);static constexpr std::uint32_t Version=1; \
    static constexpr std::array Fields{__VA_ARGS__};static constexpr auto Layout=fields::LayoutHash<T>(Fields); \
    static constexpr bool StableFieldsSnapshot=true;static constexpr bool NativeSnapshot=false; \
    static const char* Help()noexcept{return ComponentHelp<T>();} \
    static constexpr TyeEcsComponentContractV1 Contract{Type,Layout,Version,sizeof(T)}; \
    static bool Validate(std::span<const std::byte> bytes) noexcept { \
        if(bytes.size()!=sizeof(T))return false;T value;std::memcpy(&value,bytes.data(),sizeof(value));return Valid(value);} \
    static bool Encode(const T& value,std::vector<std::uint8_t>& out) noexcept { \
        return Valid(value) && fields::Encode(value,Type,Version,Fields,out);} \
    static bool Decode(std::span<const std::uint8_t> bytes,T& out) noexcept {T value; \
        if(!fields::Decode(bytes,Type,Version,Fields,value) || !Valid(value))return false;out=value;return true;} \
};
TYE_UI_DEF(Canvas,"canvas","UI Canvas",
    TYE_UI_FIELD(Canvas,Enabled,Boolean32,1),TYE_UI_FIELD(Canvas,ReferenceWidth,Float32,2),
    TYE_UI_FIELD(Canvas,ReferenceHeight,Float32,3),TYE_UI_FIELD(Canvas,ScaleMode,Unsigned32,4),
    TYE_UI_FIELD(Canvas,SortOrder,Int32,5),TYE_UI_FIELD(Canvas,Modal,Boolean32,6))
TYE_UI_DEF(RectTransform,"rect_transform","UI Rect Transform",
    TYE_UI_FIELD(RectTransform,AnchorMinX,Float32,1),TYE_UI_FIELD(RectTransform,AnchorMinY,Float32,2),
    TYE_UI_FIELD(RectTransform,AnchorMaxX,Float32,3),TYE_UI_FIELD(RectTransform,AnchorMaxY,Float32,4),
    TYE_UI_FIELD(RectTransform,PivotX,Float32,5),TYE_UI_FIELD(RectTransform,PivotY,Float32,6),
    TYE_UI_FIELD(RectTransform,PositionX,Float32,7),TYE_UI_FIELD(RectTransform,PositionY,Float32,8),
    TYE_UI_FIELD(RectTransform,Width,Float32,9),TYE_UI_FIELD(RectTransform,Height,Float32,10),
    TYE_UI_FIELD(RectTransform,Order,Int32,11),TYE_UI_FIELD(RectTransform,Visible,Boolean32,12))
TYE_UI_DEF(UiStyle,"style","UI Style",
    TYE_UI_FIELD(UiStyle,Background,Float3,1),TYE_UI_FIELD(UiStyle,BackgroundAlpha,Float32,2),
    TYE_UI_FIELD(UiStyle,Border,Float3,3),TYE_UI_FIELD(UiStyle,BorderAlpha,Float32,4),
    TYE_UI_FIELD(UiStyle,BorderWidth,Float32,5),TYE_UI_FIELD(UiStyle,CornerRadius,Float32,6),
    TYE_UI_FIELD(UiStyle,Padding,Float32,7),TYE_UI_FIELD(UiStyle,Opacity,Float32,8))
TYE_UI_DEF(UiText,"text","UI Text",TYE_UI_TEXT(UiText,Value,1),TYE_UI_TEXT(UiText,FontFamily,2),
    TYE_UI_FIELD(UiText,FontSize,Float32,3),TYE_UI_FIELD(UiText,Color,Float3,4),
    TYE_UI_FIELD(UiText,Alpha,Float32,5),TYE_UI_FIELD(UiText,Alignment,Unsigned32,6))
TYE_UI_DEF(UiImage,"image","UI Image",TYE_UI_TEXT(UiImage,Source,1),TYE_UI_FIELD(UiImage,Opacity,Float32,2))
TYE_UI_DEF(UiButton,"button","UI Button",TYE_UI_FIELD(UiButton,Interactable,Boolean32,1),TYE_UI_TEXT(UiButton,Action,2),
    TYE_UI_FIELD(UiButton,Normal,Float3,3),TYE_UI_FIELD(UiButton,Hover,Float3,4),TYE_UI_FIELD(UiButton,Pressed,Float3,5))
TYE_UI_DEF(UiProgressBar,"progress_bar","UI Progress Bar",TYE_UI_FIELD(UiProgressBar,Minimum,Float32,1),
    TYE_UI_FIELD(UiProgressBar,Maximum,Float32,2),TYE_UI_FIELD(UiProgressBar,Value,Float32,3),TYE_UI_FIELD(UiProgressBar,Fill,Float3,4))
TYE_UI_DEF(UiInputField,"input_field","UI Input Field",TYE_UI_TEXT(UiInputField,Value,1),TYE_UI_TEXT(UiInputField,Placeholder,2),
    TYE_UI_FIELD(UiInputField,MaxLength,Unsigned32,3),TYE_UI_FIELD(UiInputField,Password,Boolean32,4),
    TYE_UI_FIELD(UiInputField,Interactable,Boolean32,5),TYE_UI_TEXT(UiInputField,Action,6))
TYE_UI_DEF(UiScrollView,"scroll_view","UI Scroll View",TYE_UI_FIELD(UiScrollView,Horizontal,Boolean32,1),TYE_UI_FIELD(UiScrollView,Vertical,Boolean32,2))
TYE_UI_DEF(UiToggle,"toggle","UI Toggle",TYE_UI_FIELD(UiToggle,Checked,Boolean32,1),
    TYE_UI_FIELD(UiToggle,Interactable,Boolean32,2),TYE_UI_TEXT(UiToggle,Action,3))
TYE_UI_DEF(UiSlider,"slider","UI Slider",TYE_UI_FIELD(UiSlider,Minimum,Float32,1),TYE_UI_FIELD(UiSlider,Maximum,Float32,2),
    TYE_UI_FIELD(UiSlider,Value,Float32,3),TYE_UI_FIELD(UiSlider,Step,Float32,4),TYE_UI_FIELD(UiSlider,Interactable,Boolean32,5),TYE_UI_TEXT(UiSlider,Action,6))
TYE_UI_DEF(UiLayout,"layout","UI Layout",TYE_UI_FIELD(UiLayout,Mode,Unsigned32,1),
    TYE_UI_FIELD(UiLayout,Gap,Float32,2),TYE_UI_FIELD(UiLayout,Columns,Unsigned32,3))
TYE_UI_DEF(UiSlot,"slot","UI Slot",TYE_UI_FIELD(UiSlot,MarginX,Float32,1),TYE_UI_FIELD(UiSlot,MarginY,Float32,2),
    TYE_UI_FIELD(UiSlot,Grow,Float32,3),TYE_UI_FIELD(UiSlot,AlignX,Unsigned32,4),TYE_UI_FIELD(UiSlot,AlignY,Unsigned32,5))
TYE_UI_DEF(UiBinding,"binding","UI Binding",TYE_UI_TEXT(UiBinding,Source,1),TYE_UI_TEXT(UiBinding,Text,2),
    TYE_UI_TEXT(UiBinding,Visible,3),TYE_UI_TEXT(UiBinding,Progress,4),TYE_UI_TEXT(UiBinding,Fill,5),
    TYE_UI_TEXT(UiBinding,Interactable,6),TYE_UI_TEXT(UiBinding,Event,7))
TYE_UI_DEF(UiTheme,"theme","UI Theme",TYE_UI_TEXT(UiTheme,FontFamily,1),TYE_UI_FIELD(UiTheme,FontScale,Float32,2),
    TYE_UI_FIELD(UiTheme,Text,Float3,3),TYE_UI_FIELD(UiTheme,Secondary,Float3,4),TYE_UI_FIELD(UiTheme,Panel,Float3,5),
    TYE_UI_FIELD(UiTheme,Button,Float3,6),TYE_UI_FIELD(UiTheme,Hover,Float3,7),TYE_UI_FIELD(UiTheme,Pressed,Float3,8),
    TYE_UI_FIELD(UiTheme,Progress,Float3,9))
TYE_UI_DEF(UiThemeOverride,"theme_override","UI Theme Override",TYE_UI_FIELD(UiThemeOverride,LocalFont,Boolean32,1),
    TYE_UI_FIELD(UiThemeOverride,LocalColor,Boolean32,2),TYE_UI_FIELD(UiThemeOverride,Secondary,Boolean32,3),
    TYE_UI_FIELD(UiThemeOverride,LocalButton,Boolean32,4),TYE_UI_FIELD(UiThemeOverride,LocalProgress,Boolean32,5),
    TYE_UI_FIELD(UiThemeOverride,UsePanel,Boolean32,6))
TYE_UI_DEF(UiPrefabSlot,"prefab_slot","UI Prefab Slot",TYE_UI_TEXT(UiPrefabSlot,Outlet,1),TYE_UI_TEXT(UiPrefabSlot,Mount,2))
#undef TYE_UI_DEF
#undef TYE_UI_FIELD
#undef TYE_UI_TEXT
using UiComponentTypes=std::tuple<Canvas,RectTransform,UiStyle,UiText,UiImage,UiButton,UiProgressBar,UiInputField,UiScrollView,UiToggle,UiSlider>;
using LayoutComponentTypes=std::tuple<UiLayout,UiSlot>;
using BindingComponentTypes=std::tuple<UiBinding>;
using ThemeComponentTypes=std::tuple<UiTheme,UiThemeOverride,UiPrefabSlot>;
using AllUiComponentTypes=decltype(std::tuple_cat(UiComponentTypes{},LayoutComponentTypes{},BindingComponentTypes{},ThemeComponentTypes{}));
struct UiComponentSchema final {
    TyeEcsComponentContractV1 Contract;
    const char* StableName;const char* Name;
    std::span<const fields::Field> Fields;
    fields::ValidateComponent Validate;
    std::uint32_t (*SetDefault)(const TyeEcsWriteApiV1&,void*,TyeEcsEntityV1);
    const char* Help;
};
template<class T>constexpr const char* ComponentHelp() {
    if constexpr(std::is_same_v<T,Canvas>)return "Canvas 根；ScaleMode：0 固定逻辑像素，1 参考分辨率等比适配。SortOrder 小的先绘制。";
    if constexpr(std::is_same_v<T,RectTransform>)return "锚点/枢轴 0–1，左上原点、Y 向下；拉伸尺寸=父尺寸×锚点跨度+Width/Height。父实体须为 Canvas 或 UI Rect。";
    if constexpr(std::is_same_v<T,UiTheme>)return "子项继承最近的主题。字号倍率 0.25–4。面板底色由子项的 UsePanel 启用。";
    if constexpr(std::is_same_v<T,UiThemeOverride>)return "Local 使用本控件原值。Secondary 使用次要文字颜色。UsePanel 将主题底色应用到 UI Style。";
    if constexpr(std::is_same_v<T,UiPrefabSlot>)return "容器填 Outlet，Prefab 根填 Mount。同一 World 的 Outlet 名称须唯一。未匹配的挂件暂不显示。";
    if constexpr(std::is_same_v<T,UiBinding>)return "数据源留空时继承父级。属性留空时使用组件原值，事件留空时沿用控件 Action。";
    if constexpr(std::is_same_v<T,UiLayout>)return "子项布局 0 自由，1 水平，2 垂直，3 等分网格，4 叠加。Gap 控制间距，Columns 控制网格列数。";
    if constexpr(std::is_same_v<T,UiSlot>)return "父布局控制位置。Margin 为两侧间距，Grow 按权重分配主轴剩余空间。对齐 0 起点，1 居中，2 末端，3 填充。";
    if constexpr(std::is_same_v<T,UiStyle>)return "背景/边框 RGB 与 Alpha 为 0–1；边框、圆角和内边距使用逻辑像素。";
    if constexpr(std::is_same_v<T,UiText>)return "Value 是字面 UTF-8；Alignment：0 左，1 中，2 右。默认 tye-ui 为拉丁字体，CJK 由项目提供字体。";
    if constexpr(std::is_same_v<T,UiImage>)return "Source 为项目提供的 UiImage 资源键；空值显示空图。不会直接读取磁盘路径。";
    if constexpr(std::is_same_v<T,UiButton>)return "与 Text/Image 组合；点击返回实体身份和 Action，回调由项目处理。";
    if constexpr(std::is_same_v<T,UiProgressBar>)return "Value 范围 Minimum–Maximum；Maximum 必须大于 Minimum。进度条不修改玩法数值。";
    if constexpr(std::is_same_v<T,UiInputField>)return "输入值写回 ECS；Value 最多 255 UTF-8 字节。Password 只改变显示，组件与存档仍保留原值。";
    if constexpr(std::is_same_v<T,UiScrollView>)return "子实体组成滚动内容；滚动偏移属于运行交互状态，位置由子实体 Rect 决定。";
    if constexpr(std::is_same_v<T,UiToggle>)return "Checked 写回 ECS；Action 为项目事件名。使用独立子实体添加文字标签。";
    return "Value 范围 Minimum–Maximum，Step 必须大于 0；交互写回 ECS 并返回 Action。";
}
inline constexpr auto UiSchemas=[]<class... Ts>(std::tuple<Ts...>*){
    return std::array{UiComponentSchema{UiDefinition<Ts>::Contract,UiDefinition<Ts>::StableName,UiDefinition<Ts>::Name,
        UiDefinition<Ts>::Fields,&UiDefinition<Ts>::Validate,
        [](const TyeEcsWriteApiV1& api,void* world,TyeEcsEntityV1 e){const Ts value{};
            return api.QueueSetComponent(world,UiDefinition<Ts>::Type,e,&value,sizeof(value));},ComponentHelp<Ts>()}...};
}(static_cast<AllUiComponentTypes*>(nullptr));
inline const UiComponentSchema* FindUiSchema(std::uint64_t type) noexcept {
    for(const auto& s:UiSchemas)if(s.Contract.TypeId==type)return &s;return nullptr;
}
} // namespace tye::ui::components
