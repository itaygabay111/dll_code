#pragma once

#ifdef MY_STREAMING_API_EXPORTS
#define STREAMING_API __declspec(dllexport)
#else
#define STREAMING_API __declspec(dllimport)
#endif