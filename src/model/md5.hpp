#pragma once

#include <string>

namespace tv {

/**
 * MD5 of `data` as 32 lowercase hex digits (RFC 1321). Only for the Subsonic
 * API's token sign-in (token = md5(password + salt)); not for security.
 */
std::string md5_hex(const std::string& data);

}  // namespace tv
