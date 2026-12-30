# SrumViewer

[English](README.md) · **Türkçe**

SrumViewer, SRUM'u (System Resource Usage Monitor) okur. Windows bu veritabanına yaklaşık saatte bir hangi programların, ne kadar süre çalıştığını ve ne kadar veri gönderip aldığını yazar. Son 24 saati gösterir, bu sürede silinmiş programlar da listede görünür. FiveM ve diğer oyunlarda manuel PC kontrolü için yapıldı.

made by Nors

## Kullanım
`SrumViewer.exe`'yi [Releases](../../releases) sayfasından indirip çalıştır. Windows yönetici izni ister, çünkü veritabanı Windows açıkken kilitlidir. Windows 10 veya 11 (64 bit) yeterli, başka bir şey gerekmez. Veritabanını hiçbir zaman değiştirmez: geçici klasördeki bir kopyayla çalışır ve onu hemen siler.

**Son bir saat eksik olabilir.** Windows yeni kayıtları önce bellekte tutar, yaklaşık saatte bir ve kapanırken kaydeder. En yeni kaydın saati alt satırda yazar.

## İki görünüm
İkisi de sadece son 24 saati gösterir. Kopya dosyalarda bu, en yeni kayıttan önceki 24 saattir. Bypass kontrolleri tüm veritabanına bakar.

- **Programs**: Her program için tek satır. Windows'un o program hakkında kaydettiği her şey toplanır.
- **Records**: Tüm kayıtlar tek tek, zaman sırasıyla, her saatte gönderilen ve alınan veriyle. Enerji kayıtları **Other** açılana kadar gizlidir. Bir programa sağ tıklayıp **Show only its records** dersen sadece onun geçmişini görürsün.

| Sütun | Ne gösterir |
|---|---|
| Last Seen | Programın en yeni kaydı. Windows yaklaşık saatte bir yazar, yani program bu saatten önceki bir saat içinde kullanılmıştır |
| User | Programı kullanan hesaplar |
| Status | On disk (diskte), Not on disk (diskte yok), No drive (disk şu an takılı değil), Network (kontrol edilmez) veya Name only |
| Signature | Diskteki dosyanın dijital imzası |
| Sent / Received | Programın gönderdiği ve aldığı veri |
| Active Time | Windows'un saydığı aktif süre. Aynı anda birkaç kez açıksa hepsi toplanır |

**Name only**: Windows bazı kayıtları yol olmadan, sadece programın adı, derlenme zamanı ve checksum'ı ile yazar. SrumViewer bunları PC'deki programlarla karşılaştırır. Aynı dosyayı bulursa yolunu gösterir ve iki kaydı birleştirir. Bulamazsa program silinmiş, güncellenmiş veya başka bir yerde olabilir.

**Detaylar** (çift tıklama klasörü açar; detaylar için Enter veya sağ tık): ilk ve son görülme, pencerenin önde kaldığı süre, klavye ve fare kullanımı, disk kullanımı, aynı adlı diğer dosyalar ve en yeni kayıtlar.

## Kayıtlar
| Tür | Windows ne kaydetmiş |
|---|---|
| App usage | Programın yaklaşık bir saatteki aktif süresi, işlemci ve disk kullanımı |
| Network | Ne kadar gönderip aldığı ve hangi ağdan (Wi-Fi adıyla) |
| Connections | PC'nin ağa ne zaman bağlandığı ve ne kadar bağlı kaldığı |
| Timeline | Programın çalıştığı zamanlar, dakikası dakikasına, önde kaldığı süreyle. Genelde sadece son günler tutulur |
| Other | Kullanım aralıkları, bildirimler, enerji ve pil |

Windows program ve ağ kayıtlarını genelde 30-60 gün tutar. Enerji ve bildirim kayıtları çok daha uzun kalabilir.

## Filtreler
**Not on disk**, **On disk**, **Since logon** ve **Used network** birlikte çalışır: satır açık olanların hepsine uymalıdır. Records görünümündeki tür filtrelerinde birine uyması yeterlidir. Arama kutusu ad, yol, imza sahibi, kullanıcı ve ağ adlarında arar.

## SRUM Bypass
**SRUM Bypass** butonu, SRUM'un silindiğine, değiştirildiğine veya kaydın engellendiğine dair izleri arar:

| Kontrol | Neye bakar |
|---|---|
| Database deleted | Journal'da silinen veya adı değiştirilen `SRUDB.dat` ya da klasörü. Detayda journal'ın ne kadar geriye gittiği yazar |
| Journal reset | Journal silinip yeniden oluşturulmuş veya küçültülmüş mü? |
| Database missing or made again | Eksik, salt okunur veya Windows'tan daha yeni veritabanı |
| Recording turned off | Veritabanını yazan Diagnostic Policy Service (DPS) ve kayıt defterindeki kaydediciler |
| Record history | Az günlük kayıt veya boş bir tablo |
| Recording stopped | PC açıkken son 4 saatte yeni kayıt olmaması |
| Clock set back | Saatleri geriye giden kayıtlar: PC'nin saati değiştirilmiş |
| Damaged database | Okunamayan sayfalar |

FAIL açık bir işarettir, WARN "yakından bak" demektir. Temizlik ve tweak programları da bunların bazılarına yol açar, bu yüzden hiçbiri tek başına kanıt değildir.

## Kontroller
- Sıralamak için sütun başlığına tıkla, genişlik için iki başlığın arasındaki çizgiyi sürükle.
- Bir satıra sağ tıklayınca detaylarını gösterebilir veya kopyalayabilir, sadece onun kayıtlarını görebilir, klasörünü veya özelliklerini açabilirsin. **View on VirusTotal**, dosyanın SHA256 sayfasını tarayıcıda açar; dosyanın kendisi yüklenmez.
- Kopyalanmış dosyaları okumak için `SRUDB.dat`'ı, klasörü veya `.zip`'i pencereye sürükle. `SrumViewer.exe <yol>` da aynısını yapar. Yanında `SRU*.log` dosyaları ve `SOFTWARE` kayıt defteri dosyası varsa en yeni kayıtlar, kullanıcı ve Wi-Fi adları da görünür. **Back to this PC** geri döner. Kopya dosyalar bu PC'nin diskiyle karşılaştırılmaz.
- Tuşlar: F5 yenile · Ctrl+F ara · Ctrl+C detayları kopyala · Enter detaylar · oklar, PgUp, PgDn, Home, End gezinme · Esc kapat.

Program beklenmedik şekilde kapanırsa exe'nin yanına `SrumViewer-error.txt` yazar.

## Derleme
Hiçbir üçüncü parti kütüphane kullanmaz, sadece Windows'un kendisini kullanır. MinGW-w64 ile `build.bat` (Windows) veya `./build_mingw.sh` (Linux) çalıştır.

- `src/core`: veritabanı biçimi, SRUM kayıtları ve kayıt defteri dosyası okuyucusu. `tests/selftest.cpp` ilk ikisini test eder.
- `src/win`: kilitli veritabanını okuma, diskteki dosyalar ve imzalar, bypass kontrolleri ve pencere.
