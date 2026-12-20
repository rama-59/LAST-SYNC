#pragma once

#include <cstddef>
#include <deque>
#include <utility>

/** @brief エディタ操作前の値コピーを保持するUndo/Redo履歴です。 */
template <typename TValue>
class EditorHistory final
{
public:
    /** @brief 履歴の最大件数を指定して生成します。 */
    explicit EditorHistory(std::size_t _capacity = 32) : m_capacity(_capacity) {}

    /** @brief 操作前の値をUndo履歴へ追加してRedo履歴を破棄します。 */
    void Push(const TValue& _value)
    {
        if (m_capacity == 0)
        {
            return;
        }
        if (m_undo.size() >= m_capacity)
        {
            m_undo.pop_front();
        }
        m_undo.push_back(_value);
        // 新しい編集からは、取り消し前の別の編集へ進み直せません。
        m_redo.clear();
    }

    /** @brief 現在値をRedoへ退避して直前の値へ戻します。 */
    bool Undo(TValue& _value)
    {
        if (m_undo.empty())
        {
            return false;
        }
        if (m_redo.size() >= m_capacity)
        {
            m_redo.pop_front();
        }
        m_redo.push_back(_value);
        _value = std::move(m_undo.back());
        m_undo.pop_back();
        return true;
    }

    /** @brief 現在値をUndoへ退避して取り消した値を復元します。 */
    bool Redo(TValue& _value)
    {
        if (m_redo.empty())
        {
            return false;
        }
        if (m_undo.size() >= m_capacity)
        {
            m_undo.pop_front();
        }
        m_undo.push_back(_value);
        _value = std::move(m_redo.back());
        m_redo.pop_back();
        return true;
    }

    /** @brief UndoとRedoの履歴をすべて破棄します。 */
    void Clear()
    {
        m_undo.clear();
        m_redo.clear();
    }
    /** @brief Undo可能な件数を取得します。 */
    std::size_t UndoCount() const { return m_undo.size(); }

private:
    std::size_t m_capacity = 32;
    std::deque<TValue> m_undo;
    std::deque<TValue> m_redo;
};

