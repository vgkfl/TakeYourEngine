#ifndef TYE_ECS_JOB_HPP
#define TYE_ECS_JOB_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <Ecs/include/Support/tye/ecs/EcsBatchCommand.hpp>

namespace tye::ecs {

// Specialize this for each registered component. The contract is checked
// against the provider catalog at Bind, before any typed pointer is used.
template <typename T>
struct EcsComponentTraits;

namespace detail {

template <typename T, bool Writable>
struct JobAccess {
    using Component = T;
    static constexpr bool Write = Writable;
};

template <typename... Access>
struct JobAccessList {};

template <typename Head, typename List>
struct PrependJobAccess;

template <typename Head, typename... Tail>
struct PrependJobAccess<Head, JobAccessList<Tail...>> {
    using Type = JobAccessList<Head, Tail...>;
};

template <typename T, bool Write, typename List>
struct MergeJobAccess;

template <typename T, bool Write>
struct MergeJobAccess<T, Write, JobAccessList<>> {
    using Type = JobAccessList<JobAccess<T, Write>>;
};

template <typename T, bool Write, typename Head, typename... Tail>
struct MergeJobAccess<T, Write, JobAccessList<Head, Tail...>> {
    using Type = std::conditional_t<
        std::is_same_v<T, typename Head::Component>,
        JobAccessList<JobAccess<T, Head::Write || Write>, Tail...>,
        typename PrependJobAccess<
            Head,
            typename MergeJobAccess<T, Write, JobAccessList<Tail...>>::Type>::Type>;
};

template <typename T, typename... Access>
struct JobColumn;

template <typename T, typename Head, typename... Tail>
struct JobColumn<T, Head, Tail...> {
    static constexpr std::size_t Index = [] {
        if constexpr (std::is_same_v<T, typename Head::Component>) return std::size_t{0};
        else return std::size_t{1} + JobColumn<T, Tail...>::Index;
    }();
    static constexpr bool Write = [] {
        if constexpr (std::is_same_v<T, typename Head::Component>) return Head::Write;
        else return JobColumn<T, Tail...>::Write;
    }();
};

template <typename T>
struct JobColumn<T> {
    static_assert(!std::is_same_v<T, T>, "The component is not declared by this ECS Job.");
};

template <typename... Access>
constexpr bool HasWrite = (Access::Write || ...);

template <typename T, typename Access>
constexpr ComponentBatchAccess MakeJobAccess() noexcept {
    return ComponentAccess<T>(
        EcsComponentTraits<T>::Type,
        EcsComponentTraits<T>::LayoutHash,
        EcsComponentTraits<T>::Version,
        Access::Write ? CommandAccessMode::Write : CommandAccessMode::Read);
}

}  // namespace detail

template <typename... Access>
class EcsJobBatchView;

// Views and references are borrowed only until the synchronous visit callback
// returns. Neither callbacks nor component pointers are retained by the Job.
template <typename... Access>
class EcsJobRowView final {
public:
    EcsJobRowView(const EcsJobRowView&) = delete;
    EcsJobRowView& operator=(const EcsJobRowView&) = delete;
    EcsJobRowView(EcsJobRowView&&) = delete;
    EcsJobRowView& operator=(EcsJobRowView&&) = delete;

    [[nodiscard]] TyeEcsEntityV1 Entity() const noexcept { return _entity; }

    template <typename T>
    [[nodiscard]] const T& Read() const noexcept {
        constexpr auto column = detail::JobColumn<T, Access...>::Index;
        return *static_cast<const T*>(_values[column]);
    }

    template <typename T>
    [[nodiscard]] T& Write() const noexcept {
        constexpr auto column = detail::JobColumn<T, Access...>::Index;
        static_assert(detail::JobColumn<T, Access...>::Write,
                      "Write<T>() needs a Write<T>() declaration at Bind.");
        return *static_cast<T*>(_writable[column]);
    }

private:
    friend class EcsJobBatchView<Access...>;

    EcsJobRowView(TyeEcsEntityV1 entity, const void* const* values,
                  void* const* writable) noexcept
        : _entity(entity), _values(values), _writable(writable) {}

    TyeEcsEntityV1 _entity{};
    const void* const* _values = nullptr;
    void* const* _writable = nullptr;
};

template <typename... Access>
class EcsJobBatchView final {
public:
    EcsJobBatchView(const EcsJobBatchView&) = delete;
    EcsJobBatchView& operator=(const EcsJobBatchView&) = delete;
    EcsJobBatchView(EcsJobBatchView&&) = delete;
    EcsJobBatchView& operator=(EcsJobBatchView&&) = delete;

    [[nodiscard]] std::uint32_t Size() const noexcept { return _rows; }

    [[nodiscard]] auto Rows() const noexcept {
        return std::views::iota(std::uint32_t{0}, _rows);
    }

    template <typename T>
    [[nodiscard]] const T& Read(std::uint32_t row) const {
        return At(row).template Read<T>();
    }

    template <typename T>
    [[nodiscard]] T& Write(std::uint32_t row) const {
        return At(row).template Write<T>();
    }

    [[nodiscard]] EcsJobRowView<Access...> At(std::uint32_t row) const {
        if (row >= _rows) throw std::out_of_range("ECS Job row index is out of range.");
        // The Join ABI supplies row-major pointers, not contiguous columns.
        return {_entities[row], _values ? _values + row * sizeof...(Access) : nullptr,
                _writable ? _writable + row * sizeof...(Access) : nullptr};
    }

private:
    template <typename...>
    friend class EcsJobBinding;

    EcsJobBatchView(const TyeEcsEntityV1* entities,
                    const void* const* values, void* const* writable,
                    std::uint32_t rows) noexcept
        : _entities(entities), _values(values), _writable(writable), _rows(rows) {}

    const TyeEcsEntityV1* _entities = nullptr;
    const void* const* _values = nullptr;
    void* const* _writable = nullptr;
    std::uint32_t _rows = 0;
};

template <typename... Access>
class EcsJobBinding final {
public:
    using Row = EcsJobRowView<Access...>;
    using Batch = EcsJobBatchView<Access...>;

    EcsJobBinding() = default;
    EcsJobBinding(const EcsJobBinding&) = delete;
    EcsJobBinding& operator=(const EcsJobBinding&) = delete;
    EcsJobBinding(EcsJobBinding&&) = default;
    EcsJobBinding& operator=(EcsJobBinding&&) = default;

    [[nodiscard]] std::string_view Name() const noexcept { return _name; }

    template <typename Callback>
    Result<void> Each(CommandRunContext& context, Callback&& callback) {
        if constexpr (std::is_invocable_v<Callback&, Row&>) {
            static_assert(std::is_same_v<void, std::invoke_result_t<Callback&, Row&>>,
                          "Each callback must return void and complete synchronously.");
            return Visit<true>(context, callback);
        } else {
            static_assert(std::is_invocable_v<
                              Callback&, TyeEcsEntityV1,
                              decltype(ComponentArg<Access>(std::declval<Row&>()))...>,
                          "Each callback must accept an entity followed by its declared components.");
            using Return = std::invoke_result_t<
                Callback&, TyeEcsEntityV1,
                decltype(ComponentArg<Access>(std::declval<Row&>()))...>;
            static_assert(std::is_same_v<void, Return>,
                          "Each callback must return void and complete synchronously.");
            auto adapter = [&](Row& row) {
                callback(row.Entity(), ComponentArg<Access>(row)...);
            };
            return Visit<true>(context, adapter);
        }
    }

    template <typename Callback>
    Result<void> ForEachBatch(CommandRunContext& context, Callback&& callback) {
        static_assert(std::is_same_v<void, std::invoke_result_t<Callback&, Batch&>>,
                      "ForEachBatch callback must return void and complete synchronously.");
        return Visit<false>(context, callback);
    }

private:
    template <typename...>
    friend class EcsJobBuilder;

    EcsBatchBinding _batch;
    std::string _name;

    template <typename Field>
    static decltype(auto) ComponentArg(Row& row) noexcept {
        using T = typename Field::Component;
        if constexpr (Field::Write) return row.template Write<T>();
        else return row.template Read<T>();
    }

    template <bool EachRow, typename Callback>
    Result<void> Visit(CommandRunContext& context, Callback& callback) {
        struct VisitState final {
            Callback* User;
            bool Invalid = false;
            bool Exception = false;

            static std::uint32_t Process(void* raw,
                    const TyeEcsEntityV1* entities,
                    const void* const* values, void* const* writable,
                    std::uint32_t rows, std::uint32_t columns) noexcept {
                auto& state = *static_cast<VisitState*>(raw);
                if (!entities || (sizeof...(Access) && !values) || columns != sizeof...(Access) ||
                    rows == 0 || rows > TYE_ECS_BATCH_LIMIT_V1 ||
                    (detail::HasWrite<Access...> && !writable)) {
                    state.Invalid = true;
                    return 0;
                }
                constexpr std::array<bool, sizeof...(Access)> writes{Access::Write...};
                constexpr std::array<std::size_t, sizeof...(Access)> alignments{
                    alignof(typename Access::Component)...};
                for (std::uint32_t row = 0; row < rows; ++row)
                    for (std::uint32_t column = 0; column < columns; ++column)
                        if (!values[row * columns + column] ||
                            (reinterpret_cast<std::uintptr_t>(
                                 values[row * columns + column]) % alignments[column]) != 0 ||
                            (writes[column] &&
                             (!writable[row * columns + column] ||
                              (reinterpret_cast<std::uintptr_t>(
                                   writable[row * columns + column]) % alignments[column]) != 0))) {
                            state.Invalid = true;
                            return 0;
                        }
                try {
                    Batch batch(entities, values, writable, rows);
                    if constexpr (EachRow) {
                        for (std::uint32_t row = 0; row < rows; ++row) {
                            auto item = batch.At(row);
                            (*state.User)(item);
                        }
                    } else {
                        (*state.User)(batch);
                    }
                    return 1;
                } catch (...) {
                    state.Exception = true;
                    return 0;
                }
            }

            static std::uint32_t Read(void* raw,
                    const TyeEcsEntityV1* entities,
                    const void* const* values, std::uint32_t rows,
                    std::uint32_t columns) noexcept {
                return Process(raw, entities, values, nullptr, rows, columns);
            }

            static std::uint32_t Write(void* raw,
                    const TyeEcsEntityV1* entities,
                    const void* const* values, void* const* writable,
                    std::uint32_t rows, std::uint32_t columns) noexcept {
                return Process(raw, entities, values, writable, rows, columns);
            }
        };

        VisitState state{std::addressof(callback)};
        std::uint32_t code = TYE_ECS_INVALID_V1;
        auto leased = _batch.WithBatch(context, [&](EcsBatchView& batch) {
            if constexpr (detail::HasWrite<Access...>)
                code = batch.VisitWriteJoin(&VisitState::Write, &state);
            else
                code = batch.VisitReadJoin(&VisitState::Read, &state);
        });
        if (!leased) return leased;
        if (state.Exception)
            return Result<void>::Failure(
                "ecs.job_callback_failed", "The ECS Job callback threw.");
        if (state.Invalid)
            return Result<void>::Failure(
                "ecs.job_batch_invalid", "The ECS provider returned an invalid joined batch.");
        if (code != TYE_ECS_OK_V1)
            return Result<void>::Failure(
                "ecs.job_visit_failed",
                "The ECS joined visit failed with status " + std::to_string(code) + ".");
        return Result<void>::Success();
    }
};

template <typename... Access>
class EcsJobBuilder;

namespace detail {
template <typename List>
struct JobBuilderFor;

template <typename... Access>
struct JobBuilderFor<JobAccessList<Access...>> {
    using Type = EcsJobBuilder<Access...>;
};
}  // namespace detail

template <typename... Access>
class EcsJobBuilder final {
public:
    using Binding = EcsJobBinding<Access...>;
    static constexpr std::size_t AccessCount = sizeof...(Access);

    EcsJobBuilder() = default;
    explicit EcsJobBuilder(std::string name, CommandBindContext* context = nullptr)
        : _name(std::move(name)), _context(context) {}

    template <typename T>
    [[nodiscard]] auto With() const { return Filter<T>(false); }

    template <typename T>
    [[nodiscard]] auto Without() const { return Filter<T>(true); }

    template <typename T>
    [[nodiscard]] auto Read() const {
        using List = typename detail::MergeJobAccess<
            T, false, detail::JobAccessList<Access...>>::Type;
        using Next = typename detail::JobBuilderFor<List>::Type;
        static_assert(Next::AccessCount <= TYE_ECS_JOIN_TYPES_LIMIT_V1,
                      "An ECS Job supports no more than eight unique components.");
        Next next{_name, _context};
        next._filters = _filters;
        next._filterCount = _filterCount;
        return next;
    }

    template <typename T>
    [[nodiscard]] auto Write() const {
        using List = typename detail::MergeJobAccess<
            T, true, detail::JobAccessList<Access...>>::Type;
        using Next = typename detail::JobBuilderFor<List>::Type;
        static_assert(Next::AccessCount <= TYE_ECS_JOIN_TYPES_LIMIT_V1,
                      "An ECS Job supports no more than eight unique components.");
        Next next{_name, _context};
        next._filters = _filters;
        next._filterCount = _filterCount;
        return next;
    }

    Result<void> Build(CommandBindContext& context, Binding& output) const {
        if (sizeof...(Access) + _filterCount > TYE_ECS_JOIN_TYPES_LIMIT_V1)
            return Result<void>::Failure("ecs.job_terms_capacity", "An ECS Job supports eight terms.");
        const std::array<ComponentBatchAccess, sizeof...(Access)> data{
            detail::MakeJobAccess<typename Access::Component, Access>()...};
        std::array<ComponentBatchAccess, TYE_ECS_JOIN_TYPES_LIMIT_V1> declarations{};
        for (std::size_t i = 0; i < data.size(); ++i) declarations[i] = data[i];
        for (std::size_t i = 0; i < _filterCount; ++i) declarations[data.size() + i] = _filters[i];
        std::string name = _name;
        auto bound = output._batch.Bind(context,
            {declarations.data(), data.size() + _filterCount});
        if (bound) output._name.swap(name);
        return bound;
    }

    Result<Binding> Build() const {
        if (_context == nullptr)
            return Result<Binding>::Failure(
                "ecs.job_bind_context_missing",
                "Build() requires an ECS Job Bind context.");
        Binding output;
        auto bound = Build(*_context, output);
        if (!bound)
            return Result<Binding>::Failure(bound.GetError());
        return Result<Binding>::Success(std::move(output));
    }

private:
    template <typename...> friend class EcsJobBuilder;
    template <typename T>
    auto Filter(bool absent) const {
        auto next = *this;
        const auto term = ComponentFilter<T>(EcsComponentTraits<T>::Type,
            EcsComponentTraits<T>::LayoutHash, EcsComponentTraits<T>::Version, absent);
        for (std::size_t i = 0; i < next._filterCount; ++i)
            if (next._filters[i].Type == term.Type) {
                if (next._filters[i].Filter != term.Filter)
                    throw std::invalid_argument("An ECS Job cannot both require and exclude a type.");
                return next;
            }
        if (next._filterCount == next._filters.size())
            throw std::length_error("An ECS Job supports eight terms.");
        next._filters[next._filterCount++] = term;
        return next;
    }

    std::string _name;
    CommandBindContext* _context = nullptr;
    std::array<ComponentBatchAccess, TYE_ECS_JOIN_TYPES_LIMIT_V1> _filters{};
    std::size_t _filterCount = 0;
};

[[nodiscard]] inline EcsJobBuilder<> Job() { return {}; }

[[nodiscard]] inline EcsJobBuilder<> Job(std::string name) {
    return EcsJobBuilder<>{std::move(name)};
}

class EcsJobBindContext final {
public:
    explicit EcsJobBindContext(CommandBindContext& context) noexcept
        : _context(context) {}

    [[nodiscard]] EcsJobBuilder<> Job(std::string name) const {
        return EcsJobBuilder<>{std::move(name), std::addressof(_context)};
    }

private:
    CommandBindContext& _context;
};

}  // namespace tye::ecs

#endif  // TYE_ECS_JOB_HPP
