#pragma once
#ifdef HK_SERVER_HEADLESS
#include "ServerMath.h"
#else
#include <99-ThirdParty/Include/directxtk/include/SimpleMath.h>
#endif

/**
 * @brief 回転を表すクォータニオン型です。
 */
#ifndef HK_SERVER_HEADLESS
using Quaternion = DirectX::SimpleMath::Quaternion;
#endif


