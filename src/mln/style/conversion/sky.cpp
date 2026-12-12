#include <mln/style/conversion/sky.hpp>
#include <mln/style/conversion_impl.hpp>

namespace mln {
namespace style {
namespace conversion {

std::optional<Sky> Converter<Sky>::operator()(const Convertible& value, Error& error) const {
    if (!isObject(value)) {
        error.message = "sky must be an object";
        return std::nullopt;
    }

    Sky sky;
    const std::optional<Error> memberError = eachMember(
        value, [&](const std::string& name, const Convertible& member) { return sky.setProperty(name, member); });
    if (memberError) {
        error = *memberError;
        return std::nullopt;
    }

    return {std::move(sky)};
}

} // namespace conversion
} // namespace style
} // namespace mln
