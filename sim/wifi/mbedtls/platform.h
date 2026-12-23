#pragma once
#define mbedtls_platform_set_calloc_free(a, b) ((void)(a), (void)(b))
