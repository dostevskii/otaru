#include "app/pipe_peer.hpp"

#include <utility>

#include <QCryptographicHash>
#include <QString>

#include "app/library.hpp"   // fold_case

namespace otaru::app {

using Json = nlohmann::json;

namespace {

constexpr int kMaxDepth = 64;
constexpr qsizetype kHead = 8;   // the two sizes

quint32 size_at(const QByteArray& b, int at) {
    quint32 n = 0;
    for (int i = 0; i < 4; ++i) n |= quint32(uchar(b[at + i])) << (8 * i);
    return n;
}

}  // namespace

std::wstring pipe_name(const std::wstring& user_sid, const std::filesystem::path& folder) {
    const std::wstring text = user_sid + L"|" + fold_case(folder.wstring());
    const QByteArray hash = QCryptographicHash::hash(QByteArrayView(reinterpret_cast<const char*>(text.data()), qsizetype(text.size() * sizeof(wchar_t))),
                                                     QCryptographicHash::Sha256);
    return L"otaru-ai-" + QString::fromLatin1(hash.toHex().left(32)).toStdWString();
}

QByteArray pipe_message(const Json& json, const QByteArray& picture) {
    const std::string text = json.dump(-1, ' ', false, Json::error_handler_t::replace);
    QByteArray b;
    b.reserve(kHead + qsizetype(text.size()) + picture.size());
    for (const quint32 n : {quint32(text.size()), quint32(picture.size())})
        for (int i = 0; i < 4; ++i) b.append(char(n >> (8 * i)));
    b.append(text.data(), qsizetype(text.size()));
    return b.append(picture);
}

PipeRead read_pipe_message(const QByteArray& bytes, qint64 max_picture, Json& json, QByteArray& picture) {
    if (bytes.size() < kHead) return PipeRead::More;
    const qint64 text_size = size_at(bytes, 0), picture_size = size_at(bytes, 4), whole = kHead + text_size + picture_size;
    if (text_size > kMaxPipeText || picture_size > max_picture || bytes.size() > whole) return PipeRead::Bad;
    if (bytes.size() < whole) return PipeRead::More;
    struct TooDeep {};
    Json j;
    try {   // the parser itself does not recurse; a tree this deep would, when it is destroyed
        j = Json::parse(bytes.constData() + kHead, bytes.constData() + kHead + text_size,
                        [](int depth, Json::parse_event_t e, Json&) {
                            if (depth >= kMaxDepth && (e == Json::parse_event_t::object_start || e == Json::parse_event_t::array_start)) throw TooDeep();
                            return true;
                        });
    } catch (const TooDeep&) {
        return PipeRead::Bad;
    } catch (const Json::exception&) {
        return PipeRead::Bad;
    }
    if (!j.is_object()) return PipeRead::Bad;
    json = std::move(j);
    picture = bytes.sliced(kHead + text_size);
    return PipeRead::Whole;
}

}  // namespace otaru::app
