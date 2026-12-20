#pragma once
#ifdef HK_SERVER_HEADLESS
#include "ServerMath.h"
#else
#include <99-ThirdParty/Include/directxtk/include/SimpleMath.h>
#endif

/**
 * @brief 3次元ベクトルを表す型です。
 */
#ifndef HK_SERVER_HEADLESS
using Vector3 = DirectX::SimpleMath::Vector3;
#endif

