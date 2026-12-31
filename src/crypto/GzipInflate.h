#ifndef GZIPINFLATE_H
#define GZIPINFLATE_H

#include <QByteArray>
#include <QString>

class GzipInflate
{
public:
    // 解压标准 GZIP (RFC 1952 + RFC 1951 DEFLATE) 数据流
    static bool decompress(const QByteArray &gzipData,
                           QByteArray &outData,
                           QString *outFileName = nullptr);

    // 解压原始 DEFLATE (RFC 1951) 压缩流解压原始 DEFLATE (RFC 1951) 压缩流
    static bool inflateRaw(const unsigned char *src,
                           int srcLen,
                           QByteArray &outData);
};

#endif // GZIPINFLATE_H
