#include "mediaplugin.h"

#include <QCoreApplication>
#include <QPdfDocument>
#include <QPdfPageNavigator> // qpdfview.h only declares it
#include <QPdfView>
#include <QPointer>
#include <QThread>

namespace {

struct Document : PdfDocument {
    std::unique_ptr<QIODevice> device; // outlives pdf, which reads from it
    std::unique_ptr<QPdfDocument> pdf;
    ~Document() override { pdf.reset(); }
};

class Pages : public QObject, public PdfPages {
public:
    explicit Pages(QWidget *parent) : view_(new QPdfView(parent))
    {
        view_->setFrameShape(QFrame::NoFrame);
        view_->setPageMode(QPdfView::PageMode::SinglePage);
        view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
        connect(view_->pageNavigator(), &QPdfPageNavigator::currentPageChanged, this, [this] {
            if (onPageChanged)
                onPageChanged();
        });
    }
    ~Pages() override
    {
        if (view_)
            view_->setDocument(nullptr);
    }

    QWidget *widget() override { return view_; }
    void setDocument(std::shared_ptr<PdfDocument> next) override
    {
        auto document = std::static_pointer_cast<Document>(std::move(next));
        view_->setDocument(document ? document->pdf.get() : nullptr);
        document_ = std::move(document); // the old one goes after the view has let go of it
        if (document_)
            view_->pageNavigator()->jump(0, QPointF());
        if (onPageChanged)
            onPageChanged();
    }
    int page() const override { return view_->pageNavigator()->currentPage(); }
    int pageCount() const override { return document_ ? document_->pdf->pageCount() : 0; }
    void setPage(int page) override
    {
        if (page >= 0 && page < pageCount())
            view_->pageNavigator()->jump(page, QPointF());
    }
    void setFitWidth(bool on) override
    {
        view_->setZoomMode(on ? QPdfView::ZoomMode::FitToWidth : QPdfView::ZoomMode::FitInView);
    }

private:
    QPointer<QPdfView> view_;
    std::shared_ptr<Document> document_;
};

} // namespace

std::unique_ptr<PdfPages> makePages(QWidget *parent) { return std::make_unique<Pages>(parent); }

std::shared_ptr<PdfDocument> loadPdf(std::unique_ptr<QIODevice> device)
{
    auto document = std::make_shared<Document>();
    document->device = std::move(device);
    document->pdf = std::make_unique<QPdfDocument>(nullptr);
    document->pdf->load(document->device.get());
    if (document->pdf->status() != QPdfDocument::Status::Ready || document->pdf->pageCount() < 1)
        return nullptr;
    document->pdf->moveToThread(QCoreApplication::instance()->thread());
    document->device->moveToThread(QCoreApplication::instance()->thread());
    return document;
}
