#pragma once

#include <string>

/**
 * @brief ログの重要度を表す列挙型です。
 */
enum class LOG_LEVEL
{
	INFO,    //!< 情報ログです。
	WARNING, //!< 警告ログです。
	ERROR_VALUE,   //!< エラーログです。
    FATAL    //!< 致命的エラーログです。
};

/**
 * @brief ログを出力するためのクラスです。
 */
class Logger
{
public:
    /**
     * @brief 情報ログを出力します。
     * @param[in] _message 出力するメッセージです。
     */
    static void Info(const std::string& _message);

    /**
     * @brief 警告ログを出力します。
     * @param[in] _message 出力するメッセージです。
     */
    static void Warning(const std::string& _message);

    /**
     * @brief エラーログを出力します。
     * @param[in] _message 出力するメッセージです。
     */
    static void Error(const std::string& _message);

    /**
     * @brief 致命的エラーログを出力します。
     * @param[in] _message 出力するメッセージです。
     */
    static void Fatal(const std::string& _message);

private:
    /**
     * @brief 指定したログレベルでメッセージを出力します。
     * @param[in] _level 出力するログレベルです。
     * @param[in] _message 出力するメッセージです。
     */
    static void Write(LOG_LEVEL _level, const std::string& _message);
};
